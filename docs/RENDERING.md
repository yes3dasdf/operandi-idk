# Rendering: what we're aiming for

> **Hard fork (2026-12-09):** this fork renders only with **tetopath**. Cycles
> is gone from the application, its build and its packaging; the plan is
> [additions/tetopath-replaces-cycles.md](additions/tetopath-replaces-cycles.md).
> This page describes the fork's renderer.

Operandi renders with **tetopath**, the renderer built for this project. If
you're coming from Modo, this page explains what "it renders like Modo" does
and doesn't mean.

## The short version

**Your scene should feel like a Modo scene, and look like what tetopath
honestly makes of it.** Same ballpark, same mood. Never pixel-for-pixel.

## The four rules

1. **tetopath does the physics.** How light bounces, bends through glass,
   scatters and adds up is whatever tetopath calculates. We don't add hidden
   tweaks on top to imitate another renderer's look. If a render looks wrong,
   we fix the real cause (wrong units, a missing feature, a setting that's
   ignored, colour handled wrongly), not the symptom.

2. **Modo guides how you work.** Tools, panels, the shader tree, names,
   defaults and units follow the way Modo users already work, so you know
   where things are and what the numbers mean.

3. **Same settings, recognisable result.** Light a scene with the same lights
   at the same intensities, give it the same material settings and colour
   handling, and a Modo user should recognise the render. Expect differences
   in the fine detail: noise, caustics, glossy falloff and so on may not look
   identical. That's fine.

4. **The shader tree is a friendly front end.** The layered shader tree you
   edit turns into plain OpenPBR materials underneath. Nothing secret or
   Operandi-only, so your materials stay portable and explainable. Inline OSL
   programs on material tags are compiled by tetopath on Metal.

## One engine, one scene packet

The Preview, **Render Viewport** (F9), **Render Frame Range**, preset and
matcap thumbnails and the icon studio all use the same neutral scene packet
(`RenderMesh` values plus `Settings`) and the same render loop. There is no
second engine and no fallback: a build without the `tetopath` feature says
so instead of switching renderers.

Where tetopath cannot represent something Operandi has — a portal light, a
light group, some material node graph inputs, image displacement — it reports
that instead of approximating it. The report is shown in the Preview's
capability panel and in the render status line; those refusals are the
design, not bugs to paper over.

The renderer's own live-render, AOV, denoise and kernel work is described in
[additions/tetopath-live-renderer.md](additions/tetopath-live-renderer.md),
[additions/tetopath-backend-wiring.md](additions/tetopath-backend-wiring.md)
and [additions/tetopath-integration-todo.md](additions/tetopath-integration-todo.md).
The user-facing pages are
[The Preview](guide/src/rendering/preview.md),
[The Live Render strip](guide/src/rendering/live-render.md) and
[The Render window](guide/src/rendering/render-window.md).

## How we check it

We test the renderer at three levels:

- **Unit and packet tests** for every translation (units, colour spaces,
  material channels, lights, environments, AOVs).
- **tetopath's own smokes** (`mandelbulb_smoke`, `gpu_parity`,
  `material_smoke`, `materialx_smoke`, `shader_contract_smoke`,
  `osl_shader_plan_smoke`), run in that checkout.
- **Golden renders**: the CPU oracle and Metal must agree, and a fixed scene
  must keep its picture across changes that should not alter it.

A difference that is just "tetopath draws it slightly differently" from a
reference image isn't a bug, and we won't fake it away.

Found a render that looks clearly wrong? Use **Report Bug** in the app and
attach the scene if you can.

---

Operandi is not affiliated with or endorsed by Foundry. Modo is a trademark
of The Foundry Visionmongers Ltd.
