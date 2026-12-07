<!-- help-ids: item.create sdf.bicomplex sdf.bulbJulia sdf.burningShip sdf.celtic sdf.julia sdf.kleinian sdf.mandelbar sdf.mandelbox sdf.mandelbulb sdf.menger sdf.quaternion sdf.sierpinski ; template: concept ; since: 0.1.0 -->
# SDF items

An **SDF item** is a fractal surface described by a formula instead of polygons. The renderer marches a ray until it meets the surface, so the shape stays smooth and detailed at any size, with no mesh to subdivide or build.

SDF items are drawn by the **tetopath** Preview engine. The other engines report that they can't draw them instead of leaving a silent gap.

## Add a fractal

1. In the **Items** list, click **Add Item** and choose **SDF >** the fractal you want: **Mandelbulb**, **Menger Sponge**, **Julia**, **Mandelbox**, **Quaternion**, **Sierpinski**, **Bicomplex**, **Mandelbulb Julia**, **Burning Ship**, **Celtic**, **Mandelbar** or **Kleinian**.
2. The item appears at the origin, alone selected, with that program's defaults.
3. Open its tab in the **Properties** panel (the tab is named after the program) and adjust the shape rows.

The program is fixed when the item is made; add another entry for a different fractal. Every row change is one undo step, and an out-of-range value is refused with a message instead of being clamped.

## The viewport

An SDF item has no polygons, so the viewport shows its **march box**: the region the renderer searches for the surface. The box is solid when the item is shown and uses the selection colour when it is selected.

- Click inside the box to select the item; a mesh in front of the box still picks first.
- Move the item to place the box, and scale it uniformly to size the fractal.
- Turn on **Show Label** in the item's **Display** settings to see its name in the viewport.

The viewport does not raymarch the fractal itself: that would cost a full render every frame. Use the Preview to see the surface.

## Properties

Every program shows **Iterations**, **Epsilon**, **Max Steps**, **Max Distance** and **Field Scale**, then the rows its formula uses. Each program sets its own starting values; the tables below name the Mandelbulb's.

### Shape

| Name | What it does | Default |
|---|---|---|
| **Power** | The exponent of the escape-time step. 8 is the classic bulb; 2 is the quadratic look. Julia and Quaternion use 2 to 8. | 8 |
| **Iterations** | Distance-estimator steps per march step. More is more detail and slower. | 10 |
| **Bailout** | Escape radius for the programs that test for escape. | 2 |
| **Julia C X**, **Y**, **Z**, **W** | The constant of a Julia set. | (-0.2, 0.6, 0.2, 0.2) |
| **Slice W** | The quaternion **w** section to draw. | 0 |
| **Variant** | The quaternion step for Julia and Quaternion: **Standard**, **Conjugate** (Tricorn), **Abs** (Burning Ship) or **Celtic**. The last three are not holomorphic, so their march step is capped at 0.75. | Standard |
| **Fold Scale**, **Min Radius**, **Fixed Radius** | A Mandelbox's box-fold scale and sphere-fold radii. | -1.5, 0.5, 1 |
| **Box Limit** | A Mandelbox's box-fold limit. 1 is the classic box; smaller folds the shape tighter. | 1 |
| **Rotate**, **Rotation X**, **Y**, **Z**, **Rotation Angle** | Turn the Mandelbox once per iteration about the axis, by the angle in degrees. The axis and angle stay inert while **Rotate** is off. | off, (0, 0, 1), 0° |
| **Inversion Radius**, **Similarity Scale**, **Offset X**, **Y**, **Z**, **Min Radius** | A Kleinian limit set's sphere-inversion radius, similarity scale, translation offset and the clamp radius that keeps the inversion finite. | 1, 2, (0.5, 0.5, 0.5), 0.01 |

### March

| Name | What it does | Default |
|---|---|---|
| **Epsilon** | How close a ray must get to the surface to stop. Smaller is finer and slower. | 0.001 m |
| **Max Steps** | The most march steps per ray. | 128 |
| **Max Distance** | The longest a ray marches before it gives up. | 100 m |
| **Step Scale** | How much of each distance estimate the ray trusts per step, from 0.1 to 1. Lower is safer for the approximated families and needs more steps. | 0.9 |
| **Field Scale** | The world size of the formula before the item's own uniform scale. | 1 |

### Bounds

**Bounds Min X**, **Y** and **Z** and **Bounds Max X**, **Y** and **Z** are the march box's corners. The region must have its minimum below its maximum on every axis; a value that crosses over is refused. A shape that reaches past the box is clipped, so enlarge the box when a fractal looks cut off.

### Material

| Name | What it does | Default |
|---|---|---|
| **Name** | The material tag to shade the surface with. | Default |
| **Material** | Picks an existing material tag instead of typing one. | Default |

The note under the rows says which material shades the surface and whether it uses that material's OSL surface.

## Placement and animation

- Position and uniform scale move and size the fractal. The field is isotropic, so a rotated or non-uniformly scaled item can't be rendered as the same shape: a note in **Properties** names the problem, and the item stays where it is rather than drawing a different fractal.
- **Power**, **Iterations**, the other shape rows and the item's scale have animation channels, so the fractal can change over time. Key them in the **Channel** panel and play the range in the Preview.

## Rendering

- The Preview's **tetopath** engine raymarches the item. With **Only Selected** or **Only Visible** on, the Preview follows the same filter as the rest of the scene.
- With **Cycles** selected, the item is not drawn. The warning badge and the Engine Capabilities window name it, so the picture is never silently missing it.
- The item's material tag uses the same material pipeline as a mesh, including an OSL surface.

## Tips

- A fractal that looks empty often has its surface outside the **Bounds** box; widen the box before changing the formula rows.
- Lower **Iterations** and **Max Steps** while you scrub, then raise them for the final Preview.
- The Preview restarts when a shape row changes. With **Automatic Updates** off, press **Apply** when you have made the changes you want.

## Related

- [Items list](../panels/items-list.md)
- [Preview settings](../rendering/preview-settings.md)
