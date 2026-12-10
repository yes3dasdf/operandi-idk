<!-- help-ids: Live Render, preview snapshot ; template: panel ; since: 0.1.2 -->
# The Live Render strip

The **Live Render** strip is a thin row of the Preview's own controls, usually along the top of the **Tetopath** layout. It lets you start, hold, re-sync and save the live picture without opening the Preview window: every control works the same Preview, and shows what it is doing.

## The Tetopath layout

A new install opens on **Tetopath**, the recommended workspace: the Live Render strip across the top, the toolbox and Tool Properties on the left, the Preview in front of the 3D View in the centre, the Shader Tree above Properties on the right, and Schematic, Node View and Command History under the centre. It is first and starred in **Layout > Layouts** (and in the Layouts pie), so you can come back to it from any other layout. Pick **3D View** beside the Preview's tab to model, and the Preview tab to watch the render.

Your own arrangement is kept: switching away and back, or quitting and reopening, restores it. An existing profile keeps the layout it had; Tetopath is the first screen only for a new one.

## Parts of the strip

| Part | What it does |
|---|---|
| **Dot** | Lit orange while the render is refining samples; grey when it is off, paused or finished. |
| **Live / Stop** | **Live** opens the Preview and starts rendering even when the preference opens it paused. **Stop** closes the Preview and lets go of its memory. |
| **Sync** | Throws the live picture away and rebuilds it from the current scene. **Auto** next to it rebuilds whenever the scene changes; with Auto off, scene edits wait for **Sync**. |
| **Pause / Resume / Render again** | Holds the render at the samples in hand, carries on from them, or starts over once it has finished. Greyed until the Preview is open. |
| **Snapshot** | Saves the picture in hand as the next numbered file in the Renders folder, with the current effect, LUT and exposure applied, and adds it to the Render window's history. Greyed until there is a picture. |
| **Exposure** | The Preview's exposure in stops (EV), the same value as in its window. |
| **Quality** | The Preview's sampling preset: **Draft**, **Normal**, **Extended** or **High**. A hand-tuned sample count or noise threshold shows as **Custom**. |
| **Status** | What the render is doing, or the named reason it cannot start. A **Sync** or **Snapshot** confirmation stays up for a few seconds, then the render's status returns. |

The strip wraps onto a second row when the window is narrow, so no control is clipped away.

## Common tasks

### Save the live picture

1. Let the Preview refine as far as you need.
2. Click **Snapshot**.
3. The file appears in the Renders folder, numbered after the pictures already there, and in the Render window's history.

Snapshot never restarts the render and changes nothing in the scene.

### Freeze the scene for the live picture

1. Turn **Auto** off so editing the scene stops rebuilding the picture.
2. Paint or model without the render starting over.
3. Click **Sync** when you want the picture to catch up.

### Change the quality

1. Open the **Quality** list on the strip.
2. Pick a preset. The Preview restarts from the first sample at the new stop.

The presets set only the Preview. A final render keeps the Render item's own sample count and noise threshold.

## Related

- [The Preview](preview.md): the full window, its toolbar and engines.
- [Preview settings](preview-settings.md): every row behind the strip's controls.
- [The Render window](render-window.md): the history a Snapshot joins.
