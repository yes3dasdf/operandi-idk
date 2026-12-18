# tetopath native scene format (v0 draft)

Status: draft, Phase 0; additive output-pass extension implemented in Phase 4b
(§3 rule 12); scene version 2 adds the native Shader Tree layer model
(§3 rule 14, `46-host-shader-tree-integration.md` §9).
Owner of all details: this is OUR format — designed fresh, its only spec
input is the structural lessons in `../architecture/02-scene-and-graph.md`.

## Goals

- Human-readable, diff-able, deterministic (sorted keys, stable ids).
- Self-describing node families; version-gated upgrades.
- Binary payloads (meshes, images, volumes) referenced by hash address.

## 1. Container

```
scene.mrx container:
  scene.json        # everything textual
  payload/          # meshes, textures, EXR, VDB — addressed by sha-256
```

- Writer is deterministic: sorted entries, fixed timestamps, fixed mode bits.
- Inline small payloads (≤16 KiB, e.g. constant color textures) allowed in
  JSON as base64.

## 2. scene.json shape

```json
{
  "format": "tetopath-scene",
  "version": 1,
  "items": [
    {
      "id": 17,
      "name": "kernelSettings",
      "type": "KernelSettings",
      "channels": {
        "mode": {"v": "gpu",  "type": "string"},
        "adaptive": {"v": true, "type": "bool"},
        "adaptiveStrength": {"v": 0.33, "type": "percent"},
        "adaptiveMinSamples": {"v": 16, "type": "int"}
      }
    },
    {
      "id": 5,
      "name": "floor",
      "type": "Plane",
      "channels": {
        "y": {"v": 0, "type": "float"}
      }
    },
    {
      "id": 4,
      "name": "tiles",
      "type": "Material",
      "channels": {
        "model":     {"v": "Diffuse", "type": "string"},
        "albedo":    {"v": [0.8, 0.8, 0.8], "type": "color"},
        "roughness": {"v": 0.7, "type": "float"}
      }
    },
    {
      "id": 3,
      "name": "checker",
      "type": "TexChecker",
      "channels": {
        "colorA":    {"v": [0.8, 0.8, 0.8], "type": "color"},
        "colorB":    {"v": [0.1, 0.2, 0.3], "type": "color"},
        "scale":     {"v": [2, 2, 2], "type": "vec3"},
        "projection":{"v": "Object", "type": "string"}
      }
    }
  ],
  "links": [
    {"from": {"node": 3, "channel": "output"},
     "to":   {"item": 4, "channel": "albedo"}},
    {"from": {"node": 4, "channel": "output"},
     "to":   {"item": 5, "channel": "material"}}
  ],
  "outputs": [
    {"name": "beauty", "filePath": "render/beauty.exr", "spp": 512,
     "post": [ {"type": "Denoise"}, {"type": "Dither"} ],
     "passes": [
       {"channel": "beauty"},
       {"channel": "normal", "filePath": "render/normal.exr"},
       {"channel": "depth",  "filePath": "render/depth.exr"},
       {"channel": "material", "filePath": "render/material.exr"},
       {"channel": "albedo", "filePath": "render/albedo.exr"}
     ]}
  ]
}
```

## 3. Rules, mirroring the architecture decisions

1. **Channels are typed slots.** types: bool/int/float/percent/enum/string/
   color/vec3/angle3/distance3.
2. **String-enum subtypes** are exactly that — strings in the file, bound to
   the registry at load; unknown values fail loudly (honesty contract).
3. **Linked-wins**: a link into a channel overrides the inline value. Both
   can coexist in the file; the inline value is the unlinked fallback.
4. **Every node implicitly owns `output`** — present in the writer's output
   even when unset (the synthetic-output convention).
5. **Node type ids** are tetopath-registry integers (`typeId`), assigned in
   `src/core/nodes_registry` and *documented* in a generated
   `docs/design/00-typeids.md`; never vendor ordinals.
6. **Payload addressing:** memory content of textures/images/meshes are
   `payload/<kind>/<sha256>` paths; maybe same hash sorted once and used.
7. **Cameras** reference glTF/ABC geometry pass-through; meshes carry their
   transform as 4×4, and `shadeMode` picks pipeline topology.
8. **Lights:** `SunLight.direction` is the direction light travels; consumers
   invert it once into a to-light vector. `intensity` is a linear radiance
   multiplier. Shadows respect every renderable shape.
9. **One graph store:** scene items are graph nodes; channels are pins;
   `links` wire `output` into a consumer channel. There is no separate
   `nodes` array in tetopath's document.
10. **Materials:** a `Material` item selects its behavior with the `model`
    string channel (`Diffuse`, `Metal`, `Specular`). Shapes link a material
    with `Material.output → shape.material` (preferred), or name one inline
    via `material`/`materialId`. Inline `color`/`roughness`/`metal` remain the
    unlinked fallback.
11. **Textures:** `TexConstant`, `TexChecker`, and `TexNoise` are items with
    an implicit `output`. A link into `Material.albedo` evaluates the texture
    per hit as a color; links into `Material.roughness` or
    `Material.specular` evaluate it as a scalar (red component). Unsupported
    node kinds, noise families, and projections fail the plan loudly — no
    fake constant fallback. Details: `04-materials.md`.
12. **Output passes (additive v1 extension):** an output may carry a `passes`
    list of `{channel, filePath?, samples?}`. Channels are the closed set
    `beauty`, `normal`, `depth`, `material`, `albedo`, `noise`, `volumeDepth`,
    `density`, `temperature`, `flame`, `motion`, and `position`.
    `volumeDepth`/`density`
    are the TV1 volume passes (docs/design/69 §8; both are zero on a ray that
    misses the volume); `temperature`/`flame` are TV3. `motion` is the P4
    host-resolved guide (screen-space pixels, R=x/G=y; zero unless the CLI
    supplies `--previous-camera`). `position` is the PC7 host-resolved
    world-space primary hit (RGB), used by Fog height falloff and also
    available as a pass. Absent `passes` means
    legacy beauty-only output with output-level `post`. Only beauty runs
    `post`; data passes are linear raw float. `samples` is reserved and must
    be `0`/absent in Phase 4b. Details: `06-aov-pass-plan.md`.
13. **Adaptive sampling is a `KernelSettings` knob family**, not a pass or
    output setting: `adaptive`, `adaptiveStrength`, `adaptiveMinSamples`.
    The per-pixel counts are runtime state and are never serialized into the
    scene. Details: `08-adaptive-sampling.md`.
14. **Scene version 2: native Shader Tree layers.** `ShaderTreeRoot`,
    `ShaderTreeGroup`, and `ShaderTreeLayer` are ordinary items and links:
    `root.material` names the base material, `root.root` optionally names one
    top-level node, and groups/layers use `parent`, `mask`, and layer
    `texture` links. `effect` and `blend` are closed string enums; `order` is
    explicit, so child precedence is never derived from item order. A flat
    scene still writes version 1. The writer bumps to 2 only when layer items
    are present; readers accept versions `<= 2`, reject newer versions, and
    reject layer items inside a version-1 document rather than silently
    ignoring them. Details: `46-host-shader-tree-integration.md` §9/§18.
15. **Scene version 3: volume items.** `Volume` is an ordinary item with a
    `payload` reference to a `.tpvol` multi-field grid plus transfer channels
    (field roles, extinction, temperature mapping, flame gate, march limits).
    It is a render item, not a shape, and resolves no material. The writer
    bumps to 3 only when a `Volume` item is present; readers accept versions
    `<= 3`, reject newer versions, and reject a `Volume` inside a version-1 or
    version-2 document rather than silently ignoring it. A scene without a
    volume keeps the lowest version it needs, so v1/v2 documents stay
    byte-identical on round-trip. Details: `69-tetosim-volume-overhaul.md` §4.

## 4. CLI roundtrip

```sh
tetopath render scene.mrx -o beauty.exr \
    --spp 256 --frames 1 -f shot-100
tetopath render scene.mrx -o beauty.exr --aovs beauty,normal,depth --aov-dir aov/
tetopath pack    folder/sceneIn/  -o scene.mrx
tetopath unpack  scene.mrx -o sceneOut/
tetopath verify  scene.mrx       # re-hash payloads + schema lint
```

`tetopath pack` ≤ deterministic zipped listing; `tetopath verify` never rewrites.
At first we only round-trip materials (Phase 1 smoke test):

```
material.mrx: kernel item + one material + one noise + one link
⇒ write ⇒ read ⇒ compare the JSON tree canonicalized byte-for-byte.
```

## Open questions

- Schema validation language hand-rolled or JSON-Schema for utility tooling.
- Item/model of passes/rendersetup (version-2 milestone). Phase 4b stages
  passes as entries under `outputs[]`; v2 can promote them to `RenderPass`
  items without changing behavior.
- Float output container: Phase 4b ships the minimal uncompressed scanline
  EXR writer (RGB + scalar, one part). Compression, multipart/multi-layer,
  and deep output belong to the Phase 6 format slice; see
  `06-aov-pass-plan.md` §5 and §9.
