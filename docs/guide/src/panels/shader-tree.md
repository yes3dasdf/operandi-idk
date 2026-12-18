<!-- help-ids: Shader Tree, Shader Nodes, operandi.material.showNodes, operandi.nodeMaterial.import ; template: panel ; since: 0.1.0 -->
# Shader Tree

The **Shader Tree** lists the layers that make up how the scene renders:
materials, shaders, textures, outputs, lights and environments. Layers
higher in the list sit on top of the ones below. It is the **Shader
Tree** tab of the panel at the top right.

![The Shader Tree of a new scene](../images/panel-shader-tree.png)

## Parts

| Part | What it does |
|---|---|
| **View** | Which tree to show. |
| **Assign Material...** | Gives the selected polygons a material, as **Set Material** does. |
| **Shader Nodes** | Opens the selected material's nodes in the **Node View** panel. With no Shader Tree row selected, it uses the active item's material: a mesh item's polygon tag or an SDF item's Material field. A tag with no group yet gets one, ready to edit. |
| **Filter** | Shows only some kinds of layer. |
| **Add Layer ▾** | Adds a layer: a material, a texture, a shader, a gradient and more. |
| **F** | A filter field to find layers by name. |
| Eye column | Turns a layer on or off. |
| **B** | Blend mode. |
| **%** | How strongly the layer applies (its opacity). |
| **Effect** | What the layer sets: **Final Color**, **Alpha**, **Full Shading** and so on. |

A new scene has a **Render** item with an **Alpha Output**, a **Final
Color Output**, a **Base Shader** and a **Base Material**, plus the
**Library**, **Nodes**, **Lights**, **Environments**, **Bake Items** and
**FX** groups.

## Common tasks

- **Select a layer**: click it; its settings show in the
  [Properties panel](properties.md).
- **Select a light**: open **Lights** and click it. This selects the light
  itself, as clicking it in the Items list does, and its settings show in
  **Properties**. Shift-click selects a range and Ctrl-click (Cmd-click)
  adds or removes one.
- **Reorder**: drag a layer up or down.
- **Right-click** a layer for its menu (instance, duplicate, delete and
  more).
- **Import a node material**: **Add Layer ▾ ▸ Import Node Material…** takes a
  node graph JSON file, a tetopath `.mrx` scene, or a tetopath material
  library. Each material becomes a Node Material layer. A tetopath graph is
  kept as its own items and links (it is not translated); use the tetopath
  **Preview** to see it, as the 3D view draws the layer with the plain
  default material. Pictures a tetopath scene reads are copied into the
  project.
- **See a tetopath graph's nodes**: a tetopath Node Material layer's
  Properties has a **Nodes** button, and so does its graph's Properties in
  the **Nodes** section. **Nodes** opens the graph in the **Node View** as a
  popover by the button — a quick look that leaves your layout alone. Roll
  off it, press Esc or click **Nodes** again to close it; the circle at its
  top right pins it. **Show Graph**, beside it, opens the same graph in the
  docked Node View panel instead. The command form is
  `operandi.nodeMaterial.showGraph layer:<id> popover` (or `graph:<id>`).
  The 3D view's header, top right, has the same popover behind a **Shader
  Nodes** button (nodes icon and label, beside the labelled **Pview**
  button): it uses the selected Shader Tree layer, else the active item's
  material. With nothing to show, it still opens, empty, saying to select
  a material. Drag the popover by its title strip past the edge of the
  main window and it tears off into a floating **Node View** window that
  can live on another screen; drag that window's title strip back over
  the main window to dock it again.
- **Use tetopath's own nodes**: import a tetopath `.mrx` scene or material
  library (**Add Layer ▾ ▸ Import Node Material…**). Each `Material` in it
  becomes a Node Material layer carrying tetopath's graph as-is: its
  texture nodes, links and the Material's channels. On that layer,
  **Properties** lists the Material's own channels — albedo, roughness,
  specular, IOR, transmission, coat, sheen, emission and the rest of the
  universal-material set — except channels a texture node drives (those
  are linked in the graph). Editing a channel there renders with your
  value; the graph's own value is the default every such layer follows.
  **Nodes** opens the graph in the **Node View**, where it is editable:
  click a node to edit its channels (numbers, colours, model choices and
  text fields), add a tetopath texture node from **Add node** (or
  right-click the canvas) — Color, Checker, the fitted noises, Image
  Texture, Float/Transform/UV-projection helpers; catalog entries
  tetopath cannot evaluate yet are greyed with the reason — wire a node's
  output into a channel by
  dragging from its output socket (right edge) onto a channel socket
  (left edge) on the canvas — or with **Connect to** in the panel —
  disconnect with ✕, or delete the node. Edits are
  undoable and render through the **Preview** and **F9** (the 3D view's
  shading still shows the base colour). Material Groups keep their own
  editable editor (right-click to add nodes, drag outputs to inputs),
  whose nodes compile to tetopath Material channels in the packet; their
  right-click **Add ▸ Tetopath** menu lists tetopath's shader catalog
  (Materials, Textures and Chains), and picking one — **Universal
  Material**, say — changes the group's Shader or Material layer into
  that tetopath graph in one undo step.
- **Edit a material's nodes**: select its Material or Material Group and
  click **Shader Nodes** (or right-click the group and choose **Show as
  Nodes**). With nothing selected in the Shader Tree, the button uses the
  active item's material, so it works on polygon tags and SDF items alike.
- **Place a texture**: on its **Texture Locator** tab (in the strip down
  the right edge of **Properties**, under the layer's own tab), set **Position**,
  **Rotation** and **Size**. The chain button on each group's first row
  links X, Y and Z, as on an item's transform: off, same value, scale
  together or add together.

## In the 3D view

Set a view's shading to **Texture** or **Advanced** to see the layers on
the meshes. Image maps and procedural textures (such as **Checker** or
**Noise**) are drawn pixel by pixel, so a pattern shows on a mesh with few
polygons too, and on subdivision surfaces.

## Related

- [Set Part and Set Material](../polygon/part-material.md)
