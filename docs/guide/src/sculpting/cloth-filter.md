<!-- help-ids: sculpt.clothFilter ; template: tool ; since: 0.1.2 -->
# Cloth Filter

The **Cloth Filter** runs a cloth simulation over the whole active mesh as
you drag horizontally. It applies one of five forces to every point at
once — gravity, inflation, expansion, pinching or scaling — and settles
the result through the same point links as the [Cloth brush](cloth-brush.md).

## How to use

1. Select one or more meshes you want to filter.
2. Click **Cloth Filter** in the **Sculpt** tab (in the Brush tool set).
3. Press on an active mesh and drag horizontally. Pressing alone changes
   nothing; the distance you drag left or right sets the strength, shown as
   a percentage in the status line. Dragging right applies a positive
   strength, dragging left reverses it.
4. Pick a **Type** in Tool Properties to choose what the filter does (see
   [Filter types](#filter-types)). Settings apply from the next drag.
5. Let go to finish. Each drag is one undo step, named **Cloth Filter
   Stroke**. Press **Esc** while holding to cancel the drag and put the
   meshes back as they were before you pressed.

Vertical movement alone does not change the strength. The filter has no
brush radius or tip: it always covers every active mesh. Other sculpt
tools, selection tools and modeling tools turn it off, and turning on a
sculpt brush turns the filter off.

## Filter types

| Type | What it does |
|---|---|
| **Gravity** | Pulls every point along the chosen gravity direction (**Local**: the item's −Z axis, **World**: world down, **View**: screen down). |
| **Inflate** | Pushes points outward along the normals they had when you pressed. Drag left to pull them in instead. |
| **Expand** | Lengthens the links between points, loosening and growing the mesh. |
| **Pinch** | Pulls points toward the surface point under the press. |
| **Scale** | Scales the mesh about its item origin. **Force Axis** limits which axes may change, in the chosen **Orientation**. |

Gravity, Inflate, Expand and Pinch ignore **Force Axis**; it only masks
**Scale**. **Force Axis X**, **Y** and **Z** are greyed out for the other
types because they do not apply (UIC-117).

## Properties

| Name | What it does | Default |
|---|---|---|
| **Type** | Which filter force to apply during the drag. | Gravity |
| **Mass** | Mass of the simulated points; forces are divided by it. Range 0 to 2. | 1 |
| **Damping** | How much motion each step loses. Higher values settle sooner. Range 0 % to 100 %. | 1 % |
| **Orientation** | Coordinate space for **Gravity** and **Force Axis**: **Local** (item axes), **World** or **View** (camera axes). | World |
| **Force Axis X**, **Y**, **Z** | Allow **Scale** along that axis of the chosen **Orientation**. Greyed unless **Type** is **Scale**. | On |
| **Use Collisions** | Keep the filtered mesh outside other visible mesh items, static at the press. | Off |

The filter's settings are saved in your preferences, not in scene files,
like the sculpt brush settings.

## Limits and what is not supported yet

- Colliders are a static snapshot of other visible mesh items taken when
  the drag starts; animated or deforming colliders are not followed during
  the drag. Hidden items and non-mesh items are ignored, and active sculpt
  targets never collide with themselves.
- Sculpt masks, auto-masking, face sets, textures and region clipping are
  not in Operandi. The filter respects locked and hidden points, the
  current selection, the active falloff, and **Lock Borders** and **Lock
  Corners** instead.
- Multiresolution works on the current level: the Cloth Filter modifies
  the multires level you are editing and keeps the detail on higher levels
  through level changes, undo/redo and save/reopen.

## Tips

- A short horizontal drag gives a gentle force; drag farther for a
  stronger effect. Drag the other way to reverse it.
- To settle a mesh under gravity without changing its shape much, raise
  **Damping** and lower **Mass**.
- With **Scale**, turn off the axis checkboxes to stretch a mesh along one
  direction only.

## Related

- [Cloth brush](cloth-brush.md)
- [Move brush](move-brush.md)
- [Multiresolution](multiresolution.md)
