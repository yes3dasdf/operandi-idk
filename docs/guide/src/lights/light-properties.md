<!-- help-ids: Light Properties, Light Exposure, Shadow Samples, Shadow Softness, Shadow Bias, Two-Sided, Light Role, Light Linking, Control Light Linking ; template: panel ; since: 0.1.1 -->
# Light properties

A light's rows live in **Properties** when the light is selected (or you open its **Light** view). Alongside Type, Render, Intensity, colour and Shadow Type, every emitting light has **Exposure**, and a shadow-casting light has shadow quality rows. Area lights add **Two-Sided**, and every light has a **Role**.

## Exposure

**Exposure** brightens or dims the light in stops (EV): +1 doubles it, −1 halves it, 0 leaves **Intensity** alone. Both engines apply it as a multiplier of 2 per stop, so the same value looks the same in each. Use it for small look changes without retyping a physical intensity.

## Shadow quality

These rows appear under **Shadow Type** when it is **Ray Traced**:

| Row | What it does | Default |
|---|---|---|
| **Shadow Samples** | Rays traced per shading point. More is smoother and slower. | 1 |
| **Shadow Softness** | How far the shadow ray wanders, from a hard edge at 0 to fully soft at 100%. | 0% |
| **Shadow Bias** | How far along the surface normal the shadow ray starts, in metres. Raise it if a surface shadows itself in stripes. | 0 m |

The three rows change the Preview only while the engine is **tetopath**. Cycles traces soft shadows from the light's own size, so it ignores them, and raising Shadow Samples cannot remove its noise.

## Two-Sided

An **Area** light normally emits from its front face. Turn on **Two-Sided** to emit from the back as well: handy for a soft card between a subject and the camera. The row changes the Preview while the engine is **tetopath**; Cycles area lights stay one-sided.

## Role

**Role** names the light's job in the rig: **Key**, **Fill**, **Rim**, **Practical** or **Other**. Rendering does not depend on it. Rig presets and balancing tools use it to find the key light and scale the fill and rim around it, so give your main light **Key** and its helpers **Fill** and **Rim**.

## Light Linking

Turn on **Control Light Linking** to make a light reach only some of the scene. Pick an **Item Group** and a **Mode**:

| Mode | What the light does |
|---|---|
| **Include** | Lights only the items in the group. |
| **Exclude** | Lights every item except the group's. |

With no group picked, **Include** lights nothing and **Exclude** lights everything. Receivers include SDF items as well as meshes. The Preview applies linking on the CPU, so a linked scene renders more slowly than one without links, and its status note says so when it switches. Per-object **Receive Shadows** is separate from linking; where a renderer cannot tell the two apart, the Preview's status says what it did.

## Save and undo

Each row is one undo step, named after the row. The values save with the scene; a light left at the defaults still opens in older builds, and a light that uses an extras row needs a build that knows it.

## Related

- [Channel panel](../animation/channel-panel.md): key exposure or role over time.
- [Channel status lights](../animation/channel-status-lights.md): where a row's value comes from.
