<!-- help-ids: sculpt.cloth ; template: tool ; since: 0.1.2 -->
# Cloth brush

The **Cloth** brush treats the surface under the brush as a small piece of
cloth. It runs a quick simulation of the links between points as you drag,
so pushing, pulling or pinching an area spreads and settles through the
fabric instead of moving one dab at a time.

## How to use

1. Select the mesh you want to sculpt.
2. Click **Cloth** in the **Sculpt** tab (in the Brush tool set).
3. Press on the mesh and drag. Pressing alone changes nothing: the cloth
   stays as it is until the pointer moves. It updates in steps as the
   pointer travels, so holding still does not advance the simulation.
4. Pick a **Deformation Type** to choose how the brush pulls the cloth
   (see [Deformation types](#deformation-types)). Settings apply from the
   next stroke.
5. Hold **Ctrl** to reverse **Drag**, **Push** and **Inflate**. It has no
   effect on the other deformation types. **Shift** does not switch Cloth
   to smoothing: it keeps simulating the cloth.
6. Let go to finish. Each stroke is one undo step, named **Cloth Stroke**.
   Press **Esc** while holding to cancel the stroke and put the mesh back
   as it was before you pressed.

If the pointer leaves the mesh during a stroke, the simulation pauses.
Coming back onto the mesh resumes from the new point without a jump.

Right-drag in the viewport to change the brush size, and middle-drag to
change **Offset Amount**.

The cursor shows the simulation area while Cloth is selected. For **Local**
and **Dynamic**, the dashed ring marks where the simulation effect starts
to fade and the solid ring marks its outer limit. With **Local**, the
rings stay where you first pressed. During a **Local** stroke, if the
pointer moves past the solid limit, the cursor turns red. With **Plane**
force falloff, two short lines show the falloff plane's normal and the
surface normal.

## Deformation types

| Mode | What it does |
|---|---|
| **Drag** | Pulls points along the pointer's direction of travel. **Ctrl** pulls the other way. |
| **Push** | Pushes points into the surface, like pressing a thumb into cloth. **Ctrl** pulls them outward instead. |
| **Grab** | Grabs the cloth where you first pressed and moves it with the pointer in the plane facing the camera. |
| **Pinch Point** | Pulls points toward the brush centre. With **Plane** force falloff, it pulls them toward the falloff plane from both sides. |
| **Pinch Perpendicular** | Gathers points toward the line of the stroke from both sides and through the surface, narrowing the cloth around the stroke. |
| **Inflate** | Pushes points outward along their normals. **Ctrl** pushes inward. |
| **Expand** | Lengthens the simulated links between points, so the cloth loosens and spreads. |
| **Snake Hook** | Drags points along with the pointer as they move, stretching the cloth out like a hook. |

**Drag** is the default. **Grab** and **Snake Hook** measure the pointer
from where you first pressed; **Grab** holds points near their
press-time positions, while **Snake Hook** keeps adding to their motion
each step.

## Simulation areas and falloff

The **Simulation Area** controls how much of the mesh the cloth simulation
covers:

- **Local** (default) simulates a fixed sphere around the point where you
  first pressed. Its radius is the brush radius at the press multiplied by
  one plus **Simulation Limit**. Only points inside that sphere take part
  in the stroke. **Pin Simulation Boundary** holds the edge of this sphere
  in place.
- **Dynamic** simulates a sphere around the current pointer position,
  sized from the current brush radius multiplied by one plus **Simulation
  Limit**. The sphere moves with the brush, so new points join the
  simulation as you reach them. **Pin Simulation Boundary** does not apply.
- **Global** simulates the whole mesh. **Simulation Limit**,
  **Simulation Falloff** and **Pin Simulation Boundary** are greyed
  because the area has no outer edge.

**Simulation Falloff** says how much of the simulation limit keeps full
strength. The effect fades from full strength at the dashed ring down to
zero at the solid outer limit ring. At 0 % it starts fading at the brush
edge; at 100 % it stays at full strength all the way to the limit.

The **Force Falloff** controls how the brush force fades with distance
from the brush:

- **Radial** falls off with distance from the brush centre.
- **Plane** falls off with distance from a plane through the brush whose
  normal points along the stroke (from the press point toward the pointer
  for **Grab** and **Snake Hook**). It works like a slab: points on either
  side of the plane within the brush radius are affected.

## Collision

Turn on **Use Collision** to keep the simulated cloth from passing through
other mesh items in the scene. Every other visible mesh item counts as a
collider; the active sculpt targets never collide with themselves, and
hidden items and non-mesh items such as cameras and locators are ignored.

Colliders are taken where they are when the stroke starts and stay still
while you drag: animation and deformation of the collider are not followed
during a cloth stroke. Simulated points that move into a collider stop on
its surface with a little friction and a small offset outside it. The cost
grows with the number of collider triangles near the brush. Turn **Use
Collision** off to skip collision checks, or hide meshes you don't want
the cloth to hit.

## Properties

| Name | What it does | Default |
|---|---|---|
| **Sculpt Mode** | What the brush sculpts. Operandi sculpts mesh points, so the image and curve choices are greyed. | Automatic |
| **Offset Amount** | How strongly each cloth step pulls the surface, as a share of the brush size. | 30 % |
| **Deformation Type** | How the brush deforms the cloth. See [Deformation types](#deformation-types). | Drag |
| **Force Falloff** | **Radial**: force falls off around the brush centre. **Plane**: force falls off with distance from a plane through the brush whose normal points along the stroke. | Radial |
| **Simulation Area** | **Local**: a fixed area around the first touch. **Global**: the whole mesh. **Dynamic**: an area that moves with the brush. | Local |
| **Cloth Mass** | Mass of the simulated points. Brush forces are divided by it, so lighter cloth moves more under the same push. Range 0.01 to 2. | 1 |
| **Cloth Damping** | How much motion each step loses. Higher values settle sooner. Range 1 % to 100 %. | 1 % |
| **Simulation Limit** | How far past the brush the simulation area reaches, in brush radii. Greyed with **Global**. Range 0.1 to 10. | 2.5× |
| **Simulation Falloff** | Share of the simulation limit that keeps full strength before fading toward the outer limit. Greyed with **Global**. Range 0 % to 100 %. | 75 % |
| **Soft Body Plasti&#99;ity** | How strongly the cloth pulls back toward the shape it had when the stroke began. 0 % turns it off. Range 0 % to 100 %. | 0 % |
| **Pin Simulation Boundary** | Holds the edge of the **Local** simulation area in place so the cloth inside can move. Greyed with **Global** and **Dynamic**. | Off |
| **Use Collision** | Keeps simulated points outside other visible mesh items. Colliders stay still where they are when the stroke starts. Off skips collision checks. | Off |
| **Gravity** | Downward pull on the cloth against world up. 0 turns it off. Range 0 to 2. | 1 |
| **Lock Borders** | Points on open edges never move. The same switch as in the Sculpt tab. | Off |
| **Lock Corners** | Border points used by only one polygon never move. Also in the Sculpt tab. | On |

The **Smooth Brush** section (**Hard Brush** with the hard tip) sets the
brush tip:

| Name | What it does | Default |
|---|---|---|
| **Size** | Brush radius in screen pixels. | 10 px |
| **Auto Scale** | Keeps the brush the same size on the model when you zoom. | Off |
| **Bias** | Bends the falloff: 50 % leaves it as it is, higher makes it fuller. | 50 % |
| **Shape Preset** | The falloff from the centre to the rim: Linear, Smooth, Bulge, Fat, Sharp or Very Sharp. | Fat |
| **Brush Settings** | Opens **In Weight**, **Out Weight**, **In Slope** and **Out Slope** to shape the falloff yourself. Changing one sets **Shape Preset** to Custom. | 50 %, 50 %, 0, 0 |

## Limits and what is not supported yet

- Colliders are static snapshots taken at the press, not animated or
  deforming collision meshes, and only other visible mesh items count:
  hidden items and non-mesh items are ignored. There are no per-polygon
  collision settings.
- Sculpt masks, auto-masking, face sets, textures and region clipping are
  not in Operandi. Cloth respects locked and hidden points, the current
  selection, the active falloff, and the **Lock Borders** and **Lock
  Corners** switches instead.
- Multiresolution works on the current level: Cloth sculpts the multires
  level you are editing and keeps the detail on higher levels through level
  changes, undo/redo and save/reopen. Add multiresolution levels before
  sculpting with Cloth.
- **Sculpt Mode** offers image and curve options greyed out because
  Operandi sculpts mesh points only.

## Tips

- **Local** is the quickest to set up and keeps distant parts of the mesh
  still. Turn **Simulation Falloff** up to keep full strength farther from
  the brush, or down for a longer, softer fade toward the outer limit.
- **Gravity** is a cloth setting rather than a scene setting: it always
  pulls down along world up, and the amount is saved with the brush.
- Brush settings are kept per brush, so Cloth remembers its own size,
  strength and cloth settings when you switch to another brush.
- Symmetry works with Cloth too: each step simulates the mirrored side as
  well and keeps pairs matching.

## Related

- [Inflate brush](inflate-brush.md)
- [Move brush](move-brush.md)
- [Multiresolution](multiresolution.md)
