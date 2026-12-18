<!-- help-ids: item.create operandi.sdfMaterial.showNodes sdf.apollonian sdf.bicomplex sdf.bicomplexJulia sdf.bulbJulia sdf.burningShip sdf.celtic sdf.julia sdf.kleinian sdf.koch sdf.kochSurface sdf.mandelbar sdf.mandelbox sdf.mandelbulb sdf.menger sdf.periodicSurface sdf.planarRelief sdf.polyhedral sdf.quaternion sdf.sierpinski ; template: concept ; since: 0.1.0 -->
# SDF items

An **SDF item** is a fractal surface described by a formula instead of polygons. The renderer marches a ray until it meets the surface, so the shape stays smooth and detailed at any size, with no mesh to subdivide or build.

SDF items are drawn by the **tetopath** Preview engine. The other engines report that they can't draw them instead of leaving a silent gap.

## Add a fractal

1. In the **Items** list, click **Add Item** and choose **SDF >** the fractal you want: **Mandelbulb**, **Menger Sponge**, **Julia**, **Mandelbox**, **Quaternion**, **Sierpinski**, **Bicomplex**, **Bicomplex Julia**, **Mandelbulb Julia**, **Burning Ship**, **Celtic**, **Mandelbar**, **Kleinian**, **Apollonian**, **Koch Snowflake**, **Koch Surface**, **Periodic Surface**, **Planar Relief** or **Polyhedral KIFS**.
2. The item appears at the origin, alone selected, with that program's defaults.
3. Open its tab in the **Properties** panel (the tab is named after the program) and adjust the shape rows.

The program is fixed when the item is made; add another entry for a different fractal. Every row change is one undo step, and an out-of-range value is refused with a message instead of being clamped.

## The viewport

An SDF item has no polygons, so the viewport shows its **march box**: the region the renderer searches for the surface. The box is solid when the item is shown and uses the selection colour when it is selected.

- Click inside the box to select the item; a mesh in front of the box still picks first.
- Viewport **Move**, **Rotate**, **Scale** and **Transform** leave an SDF item alone: they refuse to start, show no handles and say to edit it in **Properties**. Use **Item Transform** in **Properties** to place it and set its uniform **Scale Factor**, and the shape rows to change the fractal itself.
- Turn on **Show Label** in the item's **Display** settings to see its name in the viewport.

The viewport does not raymarch the fractal itself: that would cost a full render every frame. Use the Preview to see the surface.

## Properties

Every program shows **Epsilon**, **Max Steps**, **Max Distance** and **Field Scale**, then the rows its formula uses; an escape-time or fold program also shows **Iterations**. Each program sets its own starting values; the tables below name the Mandelbulb's.

### Shape

| Name | What it does | Default |
|---|---|---|
| **Power** | The exponent of the escape-time step. 8 is the classic bulb; 2 is the quadratic look. Julia and Quaternion use 2 to 8. | 8 |
| **Iterations** | Distance-estimator steps per march step. More is more detail and slower. | 10 |
| **Bailout** | Escape radius for the programs that test for escape. | 2 |
| **Julia C X**, **Y**, **Z**, **W** | The constant of a Julia set. | (-0.2, 0.6, 0.2, 0.2) |
| **Slice W** | The fourth coordinate of the 3D section to draw. On the quaternion and bicomplex Mandelbrot programs it is the constant's **W**; the **Bicomplex Julia** keeps its whole constant and takes the slice from this row instead. | 0 |
| **Variant** | The quaternion step for Julia and Quaternion: **Standard**, **Conjugate** (Tricorn), **Abs** (Burning Ship) or **Celtic**. The last three are not holomorphic, so their march step is capped at 0.75. | Standard |
| **Fold Scale**, **Min Radius**, **Fixed Radius** | A Mandelbox's box-fold scale and sphere-fold radii. | -1.5, 0.5, 1 |
| **Box Limit** | A Mandelbox's box-fold limit. 1 is the classic box; smaller folds the shape tighter. | 1 |
| **Rotate**, **Rotation X**, **Y**, **Z**, **Rotation Angle** | Turn the Mandelbox once per iteration about the axis, by the angle in degrees. The axis and angle stay inert while **Rotate** is off. | off, (0, 0, 1), 0° |
| **Inversion Radius**, **Similarity Scale**, **Offset X**, **Y**, **Z**, **Min Radius** | A Kleinian limit set's sphere-inversion radius, similarity scale, translation offset and the clamp radius that keeps the inversion finite. | 1, 2, (0.5, 0.5, 0.5), 0.01 |
| **Inversion Radius**, **Similarity Scale**, **Offset X**, **Y**, **Z**, **Min Radius** | The same sphere inversion and similarity applied after the tetrahedral mirror fold that makes an Apollonian gasket. The offset picks which gasket of the family. | 1, 2, (1, 1, 1), 0.01 |
| **Half Thickness** | A Koch snowflake prism's slab half-depth along **z** (default 0.2), a Koch surface's shell half-thickness (default 0.05), a periodic surface's shell half-thickness (default 0.1), or a planar relief's slab half-thickness (default 0.15): how far the thickened surface extends either side of the fractal sheet. | 0.2 / 0.05 / 0.1 / 0.15 |
| **Surface** | A periodic surface's kind: **Gyroid**, **Schwarz P** or **Schwarz D**. They are smooth minimal surfaces that repeat in every direction, not escape-time fractals. | Gyroid |
| **Set** | A planar relief's 2D set: **Mandelbrot**, **Burning Ship**, **Tricorn**, **Celtic** or **Buffalo**. The set is drawn in the **x**–**y** plane and extruded into a slab, so it is a flat fractal face rather than a fully 3D one. | Mandelbrot |
| **Frequency** | A periodic surface's repeats per unit. 2 shows about two cells in the default box; higher packs more cells into the same space. | 2 |
| **Fold Offset** | A Menger sponge's fold period, 1.6 to 2.4. 2 is the classic sponge; lower widens the tunnels and thins the walls, higher does the opposite. Keep the step scale low at the ends of the range. | 2 |
| **Polyhedron**, **Fold Scale**, **Offset X**, **Y**, **Z** | A polyhedral KIFS's fold solid (**Tetrahedron**, **Octahedron**, **Dodecahedron** or **Icosahedron**), its scale step (greater than 1, at most 4) and translation. Changing the solid reframes the offset unless you have tuned it. The fold is an approximation at the chamber edges, so keep the step scale low if the surface looks broken. | Tetrahedron, 2, (-1.8, -0.9, 0) |

### Warps

**Warps** deform the query point once before the formula, in list order. They turn a familiar fractal into a twisted, repeated or folded version of itself without changing its program. The stack is part of the item and is saved with the scene; an older Operandi refuses a scene that contains warps instead of silently dropping them.

- **Add Warp ⏷** appends a warp of the kind you pick, with that kind's starting values.
- Each row has its kind, the **Axis** it turns or folds about, and the values the kind uses.
- **↑** and **↓** move a warp earlier or later; **Remove** takes it out. Order matters: a twist followed by a repeat is not the same field as the repeat followed by the twist.
- At most 16 warps are allowed. Every change is one undo step.

| Kind | Rows | What it does |
|---|---|---|
| **Mirror** | Axis | Folds the chosen axes to their positive side, so the shape is mirrored across them. |
| **Rotate** | Axis, Angle | Turns the field about the axis by the angle in degrees. |
| **Scale** | Factor | Scales the field. Greater than 1 shrinks it, less than 1 grows it; the distance estimate is scaled back so marching stays even. |
| **Box Fold** | Limit | Reflects points outside a box of that half-width back inside, like the Mandelbox's fold. |
| **Sphere Fold** | Min Radius, Fixed Radius | Scales points inside **Min Radius** out to **Fixed Radius** and points between the two by the radius ratio. |
| **Twist** | Axis, Angle | Twists the field about the axis, turning by the angle per unit along it. |
| **Bend** | Axis, Radius | Bends the field around the axis with that radius; a smaller radius bends tighter. |
| **Repeat** | Axis, Spacing | Repeats the field every **Spacing** units on the chosen axes. |

Mirror, Rotate, Scale, Box Fold and Sphere Fold keep the distance estimate exact. Twist, Bend and Repeat are approximations, so they can leave small holes at the default **Step Scale** of 0.9; lower **Step Scale** toward 0.5 if a warped surface looks broken. Warps do not enlarge the march box: a shape that leaves **Bounds** is clipped, so widen the bounds when a repeated or bent field runs off.

Warps are structural: changing one rebuilds the field, and they are not keyable in this version. The rows above them (power, iterations, scale and so on) still animate.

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

**Open Shader Nodes** creates the material's group in the Shader Tree when it has none (one undo step, from the material's stored settings), selects its Material there and opens its nodes in the Node View, ready to edit how tetopath shades the surface. With the SDF item selected, **M** (Set Material) names its material tag in the same dialog polygons use; the tag then edits in the Node View like any other material's. A named material that already has a group just opens it. The **Default** material has no group, so the button selects its Material in the Shader Tree instead; give the item a named material to edit nodes. The command form is `operandi.sdfMaterial.showNodes item:<id>` (without an item, the active SDF item's material). The Shader Tree's **Shader Nodes** button and `operandi.material.showNodes` reach the same editor, and also work on a mesh item's polygon material.

**OSL Role** and **OSL Source** put an inline OSL program on the same material tag (shared with every surface wearing the tag; one undo step, cleared by emptying the source). The tetopath Preview compiles it on its Metal path and it shades the fractal; the CPU oracle refuses OSL plans by name. On an SDF hit, `P` is the world hit point and `u`/`v` are 0. **Surface** and **Closure** bind; **Pattern** is reported and refused when the Preview plans. Parameter values already stored on the tag stay as they are — edit a shader's defaults in its source.

A Julia escape-time colouring of the surface (over `P.x`/`P.y`, centred and scaled by `Zoom`) as a starting point:

```osl
shader sdf_julia(
    float Zoom = 1.4,
    float CenterX = 0.0,
    float CenterY = 0.0,
    int MaxIterations = 48,
    float SeedX = -0.4,
    float SeedY = 0.6,
    output color albedo = color(0.5),
    output float roughness = 0.35,
    output float emissionWeight = 0)
{
    point p = P / (2.0 * Zoom);
    p[0] += CenterX;
    p[1] += CenterY;
    point pa = p;
    point pb = p;
    point pc = point(0.0);
    int i = 0;
    int prevIteration = MaxIterations;
    do
    {
        pc[0] = pa[0]*pb[0] - pa[1]*pb[1];
        pc[1] = pa[0]*pb[1] + pa[1]*pb[0];
        pa[0] = pc[0] + SeedX;
        pa[1] = pc[1] + SeedY;
        pb[0] = pa[0];
        pb[1] = pa[1];
        i++;
        if ((prevIteration == MaxIterations) && (sqrt(pa[0]*pa[0] + pa[1]*pa[1]) > 2.0))
        {
            prevIteration = i + 1;
        }
    } while (i < prevIteration);
    float f = float(i) / float(MaxIterations);
    albedo = mix(color(0.95, 0.5, 0.12), color(0.05, 0.0, 0.12), f);
    roughness = 0.35;
}
```

## Placement and animation

- Position and uniform scale in **Properties → Item Transform** move and size the fractal; viewport transform tools refuse an SDF item and show no handles. The field is isotropic, so a rotated or non-uniformly scaled item can't be rendered as the same shape: a note in **Properties** names the problem, the march box draws dashed, and the item stays where it is rather than drawing a different fractal. A rotated, sheared or non-uniformly scaled parent is refused the same way.
- The fractal's world size is **Field Scale** × the item's **Item Transform → Scale Factor**. **Field Scale** (in the shape rows) sets the formula's size before placement; **Scale Factor** in **Item Transform** places and scales the item, and its three axes are linked by default for an SDF item so editing one axis keeps the scale uniform. The read-only line under the shape rows shows the effective scale and the world bounds it gives. **Epsilon** and **Max Distance** also scale with that product, so a larger field stops at the same relative precision and reaches as far as the same field at its original size. The viewport march box and picking use the same effective extent, and **Preview** and final renders send the same scaled values to tetopath.
- **Power**, **Iterations**, the other shape rows and the item's scale have animation channels, so the fractal can change over time. Each shape row carries the same status circle as the Item Transform rows: click it to key the row at the current frame (a filled red dot), click again to remove the key. You can also key them in the **Channel** panel and play the range in the Preview. The Bounds rows and the Warps list are not channels and have no circle.

## Rendering

- The Preview's **tetopath** engine raymarches the item. With **Only Selected** or **Only Visible** on, the Preview follows the same filter as the rest of the scene.
- tetopath reports anything it cannot draw in this scene in the warning badge and the Engine Capabilities window, so the picture is never silently missing it.
- The item's material tag uses the same material pipeline as a mesh, including an OSL surface.

## Tips

- A fractal that looks empty often has its surface outside the **Bounds** box; widen the box before changing the formula rows.
- A periodic surface's distance estimate is only a local bound, so it starts at a cautious **Step Scale** of 0.5 and the renderer caps it there; raising it does not make the march faster.
- A planar relief's inside is an estimate, not a true distance, so it also starts at a cautious **Step Scale** of 0.5 and the renderer caps it there. If the set looks cut off, widen **Bounds** around it before raising **Iterations**.
- Lower **Iterations** and **Max Steps** while you scrub, then raise them for the final Preview.
- The Preview restarts when a shape row changes. With **Automatic Updates** off, press **Apply** when you have made the changes you want.

## Related

- [Items list](../panels/items-list.md)
- [Preview settings](../rendering/preview-settings.md)
