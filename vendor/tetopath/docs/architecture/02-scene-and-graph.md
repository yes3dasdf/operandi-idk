# 02 — Scene model and node graph

**Sources (read-only spec):** `spectral-re/docs/spectral-map/01-item-packages.md`,
`02-api-bridge.md`, `12-schematic-nodes.md`, `16-node-surface.md`. Our own
graph/format design lives in `../design/00-format.md`.

## 1. What the reference teaches (observed patterns)

1. **Every feature is an item.** Cameras, kernels, materials, textures,
   lights, volumes, post layers, projections — each is a typed item carrying
   named channels, and nothing else. Patterns observable in the binary:
   - item type string (`cmOctaneXxx`) ↔ package server ↔ per-item instance;
   - channels named after graph pins, listed per type;
   - each package has a "build graph node" method that turns channels into
     engine nodes.
   - every node package appends a synthetic `output` channel — nodes produce
     a value, consumers read the wiring.
2. **Two-layer graph model.**
   - A *typed node layer*: node items with channels and a numeric node-type
     id; portable graph serialization (OCS2-style XML) stays loss-free.
   - A *scene layer* on top: items, item graphs for placement, channel graphs
     for wiring, and a higher-level command surface that runs all UI
     operations.
3. **String-enum subtypes.** "One item type, many behaviors" families key
   their variant through a *string* channel (a 32-value noise-type ledger,
   a 21-value procedural-effect ledger, and material-string enums such as
   BRDF model). String values are translation-safe and self-describing.
4. **Defaults live engine-side** until authored; per-node type default tables
   exist and are versioned with the format.
5. **The wiring is the source of truth for consumer values**: if a channel is
   graph-linked, consumers read the linked node's evaluation, not the local
   channel value. Broken links get validated/renamed each live pass.

## 2. tetopath translation

```
Scene (document)
├── items[]                # the "every feature is an item" pattern
│     type id, name, channels (typed slots: float/int/string/color/vec3)
├── node graph             # nodes[] + links[] (out-node → in-channel)
│     node: type id, pins (from its package's pin table)
├── kernel settings        # one kernel item per scene (mode enum + knobs)
├── camera/census          # camera item(s), resolution, environment, volumes
└── views/layers           # post-layer stack items under an output item
```

- **Item registry.** tetopath keeps a generated registry of node families:
  each family = {sym, item type, pin table (name, type, default), enum
  string-lists}. Regenerated from `../design/00-format.md`'s manifest —
  same data-driven `SetupChannels` shape the reference uses, ours emitted at
  build time.
- **Eval contract.** Every node evaluated for the render resolves as:
  `linked? evaluate upstream node chain : local channel value`. The beloved
  "linked wins" rule is adopted wholesale, including background validation
  of the wiring on open/live passes.
- **Synthetic output.** Every node fabricates its `output` value channel so
  graph consumers have a uniform sink.
- **Graph containers.** tetopath has no host to lean on, so the "graph system is
  the scene service" strategy becomes: the scene document *is* the graph
  store, with placement/selection being plain fields of the editor UI, not a
  second graph. This is the deliberate simplification of going standalone.
  Phase 5d realizes it: `src/core/nodegraph.cpp` computes placement from item
  type and document order, selection/pending-link are transient canvas state,
  and `link_nodes`/`unlink_input` are the first document commands
  (`design/02-node-editor.md`).
- **Node-type ids.** tetopath assigns its own numeric ids per family (never the
  vendor's ids) in `design/00-format.md`, and the string enums (noise types,
  procedural effects, BRDF models, interpolation kinds) are re-keyed to
  tetopath's own ordinal tables with the *names* (not vendor tables) as spec
  inspiration.
- **OSL-ish dynamic pins.** The reference materializes node input pins from
  the shading program's inputs and blocks pin-with-space names. tetopath Phase 3+
  grows a shader-text-node family with the same "pins from the program" rule.

## 3. tetopath module plan

| Module | Responsibility |
|---|---|
| `src/core/scene.*` | document, items, channels, links |
| `src/core/nodegraph.*` | computed layout, closed port table, link/unlink validation (Phase 5d) |
| `src/core/nodes_registry.*` | generated pin/enum tables |
| `src/core/graph_eval.*` | linked-wins evaluation, invalid-link repair |
| `src/core/commands.*` | user-level verbs (add node, link, preset save) — command surface like the reference's `spectral.*` family |

## Open questions

- Pin-table versioning when a family grows pins (default-fill policy).
- Undo model for graph edits in the app (snapshot vs command-invert).
