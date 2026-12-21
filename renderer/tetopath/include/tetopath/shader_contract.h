// tetopath — host/kernel shader contract.
//
// One library (`tetopath.metallib`) contains several entry points, all
// authored in MSL in `src/gpu/kernels.metal`. The former GLSL → SPIR-V → MSL
// seam is archived under `archive/spv/`; there is no reflection step anymore.
//
// The manifest (`build/shader_manifest.json`) is the runtime binding truth.
// This header is the compile-time half of the same contract: device.mm uses
// these indices and tests/shader_contract.cpp checks them against the
// generated manifest. Change this header, src/gpu/entries.json, and the
// kernel declaration together.
//
// Metal's direct-binding path uses one `[[buffer(n)]]` index per resource.
// `set`/`binding` remain in the manifest as a stable identity, but they are
// not descriptor sets: every native entry uses set 0 and
// `binding == msl_index`. (Argument buffers remain a future option for
// families that outgrow direct binding.)
#pragma once

#include <cstdint>

namespace tetopath::shader {

// Schema/version 23 (2026-12-12 merge of the Operandi fork with the
// tetopath checkout): the realistic lens (design 25 section 6g, below:
// `Frame.lens_surf[10]` etc., growing the frame 496 -> 704 B) lands on the
// same contract as the S1 SDF warp stack (docs/additions/
// tetopath-breathing-fractals.md, Phase G / G2: `OslSdf` gains a fixed
// `float4 warp[16]`, the stack length in `meta2.z`, 144 -> 400 bytes). Each
// branch called its own change version 22; the merge is 23. A plan with no
// warps and no lens surfaces takes the old paths exactly.
//
// Schema/version 19: P4 MetalFX temporal-denoise seam (docs/denoise-options.md
// Appendix A, docs/design/90 §M8). Two display-stage entries bridge the packed
// float film and optional guide planes into MetalFX textures and back:
// `denoise_prepare` (film + guides -> textures) and `denoise_resolve`
// (denoised texture -> packed float3). No transport entry, binding or struct
// changes, and the default display path is untouched.
//
// Schema/version 18: O2 OSL `printf` debug ring (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3). The `OslResources` argument buffer gains a bounded
// device print ring at id 70, and the surface/pattern/closure
// visible-function signatures gain a trailing `device OslPrintRing *`. Shader
// `printf` records site ids and scalar slots; the host formats them and never
// writes stdout. Version 17 was B2b2a Stage B closure transport
// (docs/design/29 §5.5), which
// extends the `OslResources` argument buffer with a closure-role
// visible-function table, per-pixel packet scratch and a host-read closure
// status word; `Material.shader.z` selects the surface (0) or closure (1)
// table. Version 16 was O4 Stage A texture transport (docs/design/29 §5.5),
// which extended the same argument buffer with a per-program nested texture
// table (`OslTextureTable`) and a pointer array indexed by
// `Material.shader.x`; the visible-function signature gains a
// `constant OslTextureTable*`. Version 15 was O4 surface transport dispatch
// consolidation: the per-hit OSL parameter block and visible-function table
// travel with the layer program in one `OslResources` argument buffer
// (binding 30); `Material.shader` carries the program index and parameter
// offset. Version 14 was PF8
// device completion (docs/design/64 §4.PF8), which added the `post_vignette`
// entry and the optional `mask` Texture binding shared by the post chain;
// `DisplayFrame` stays 320 B (the reserved pad lane carries `vignette_strength`).
// Version 13 was PF6 post-fx residency (the text below): it grew
// `DisplayFrame` 40 -> 320 B (mip count/dims/offsets, chain slots and
// effect knobs) and added a `chain` binding plus ten post entry points. Version
// 23 is the realistic lens (design 25 §6g): it appends `Frame.lens_surf[10]`,
// `lens_meta`, `lens_meta2`, and `lens_meta3`, growing the frame 496 -> 704 B.
// Version 24 grows `EnvRecord` 112 -> 144 B with the zenith/nadir 4 Color
// Gradient lanes (`flags.z` marks the four-color branch).
// Version 12 was C3f bokeh shaping (the text below):
//
// C3f bokeh shaping appends `Frame.lens2` (x aperture edge
// softness, y central obstruction), growing the frame 480 -> 496 B. Version 11
// was the R6 Seidel aberration set (`Frame.camera5`, x spherical, y coma,
// z astigmatism, w field curvature; `Frame.camera4.z` is the gate), growing
// 464 -> 480 B. Version 10 added the optical vignette in `Frame.camera4`
// (x distance, y scale), growing the frame 448 -> 464 B. Version 9 reused the
// reserved `Frame.camera3` lanes for the near/far clip (y near, z far) without
// changing the layout. Version 8 added radial lens distortion
// (`Frame.camera3.x`); version 7 was M0's procedural `OslSdf` binding
// (docs/design/29 §6.4) with the SDF count in `Frame`; version 5 added the
// `display_film` entry (film + exposure/display/dither -> packed RGB8);
// version 4 added the function-constant table and hardware-texture argument
// buffer, with the film frame struct renamed `FilmFrame`.
inline constexpr uint32_t kContractVersion = 24;
inline constexpr uint32_t kContractSchema = 2;

inline constexpr const char* kTransportEntry = "render_sample";
inline constexpr const char* kFilmEntry = "resolve_film";
// OV6 display handoff (docs/design/34 §4.0h): resolved linear film plus the
// exposure/display/dither tail -> packed RGB8. The host `apply_post` path stays
// the reference and the fallback for any host-only post layer.
inline constexpr const char* kDisplayEntry = "display_film";
// PF6/PF8 post-fx residency (docs/design/64 §4.PF6, §4.PF8). The energy family,
// CA and Vignette run in the display command buffer before the
// exposure/display tail. Each entry receives the same DisplayFrame (chain
// layout + effect knobs), one shared chain buffer, and the optional single
// Texture record used by the CA mask pin; the tail stays on `display_film`.
inline constexpr const char* kPostSeedEntry = "post_seed";
inline constexpr const char* kPostBloomLevelEntry = "post_bloom_level";
inline constexpr const char* kPostBloomAddEntry = "post_bloom_add";
inline constexpr const char* kPostBox3Entry = "post_box3";
inline constexpr const char* kPostFlareSourcesEntry = "post_flare_sources";
inline constexpr const char* kPostFlareAddEntry = "post_flare_add";
inline constexpr const char* kPostGlareLevelEntry = "post_glare_level";
inline constexpr const char* kPostGlareAccumulateEntry = "post_glare_accumulate";
inline constexpr const char* kPostGlareAddEntry = "post_glare_add";
inline constexpr const char* kPostChromaEntry = "post_chroma";
inline constexpr const char* kPostVignetteEntry = "post_vignette";
// P4 MetalFX temporal-denoise seam (docs/denoise-options.md Appendix A). The
// two entries only run when the host requests the opt-in method; the default
// display tail never dispatches them.
inline constexpr const char* kDenoisePrepareEntry = "denoise_prepare";
inline constexpr const char* kDenoiseResolveEntry = "denoise_resolve";
// OV3.5 production caustic photon map (docs/design/36).
inline constexpr const char* kCausticTraceEntry = "trace_caustic_photons";
// Neural radiance cache training step (docs/design/43 §5.2).
inline constexpr const char* kNrcTrainEntry = "nrc_train";

inline constexpr uint32_t kWorkgroupX = 16;
inline constexpr uint32_t kWorkgroupY = 16;

// Transport is hand-written MSL. These are its direct MSL indices.
enum class TransportBinding : uint32_t {
  Frame = 0,
  Spheres = 1,
  Planes = 2,
  TriGeom = 3,
  Nodes = 4,
  TriShade = 5,
  Meshes = 6,
  Accum = 7,
  Materials = 8,
  Textures = 9,
  AovGeometry = 10,
  AovSurface = 11,
  Adaptive = 12,
  Images = 13,
  ImageTextures = 14,
  Acceleration = 15,
  Lights = 16,
  TriLight = 17,
  CausticParams = 18,
  CausticPhotons = 19,
  CausticHeads = 20,
  CausticNext = 21,
  NrcParams = 22,
  // TV2 volume transport (docs/design/69): the NRC is CPU-only, so the Metal
  // transport reuses these slots for the packed field samples (23) and the
  // per-pixel volume AOV sums (24). Both are always bound, dummy when no volume
  // is present. The manifest roles stay historical for ABI stability.
  NrcWeights = 23,
  NrcSamples = 24,
  NrcStats = 25,
  // LT2 voted photon focus (docs/design/58 §2): the path kernel appends
  // unresolved caustic receiver positions, the photon kernel aims parallel
  // beams at them. `PhotonVoteCount` is the atomic write cursor (a separate
  // 4-byte buffer so the vote records stay a plain copyable type).
  PhotonVotes = 26,
  PhotonVoteCount = 27,
  // M0 procedural SDF records (docs/design/29 §6.4). A zero count in
  // `Frame.sdf.x` keeps every pre-M0 scene bit-identical.
  Sdf = 28,
  // Flattened per-aspect environment stack (docs/design/62 §6). Always four
  // records, indexed by EnvironmentAspect, so the default and stack paths
  // share one kernel branch.
  EnvRecords = 29,
  // P5 per-hit Shader Tree program (docs/design/46 §9.5) and O4 Stage A OSL
  // surface dispatch (docs/design/29 §5.5), consolidated into one argument
  // buffer because Metal's direct-binding limit is 31 indices (0..30) and the
  // fixed transport set already fills them. Members: `layer_ops`, the plan-wide
  // OSL `params` block, the surface visible-function `programs` table, the
  // per-program nested `textures` tables, and (B2b2a) the closure
  // visible-function table, per-pixel packet scratch and closure status word.
  // A material with `shader.x >= 0` selects the role table (`shader.z` 0 =
  // surface, 1 = closure), offsets `params` by `shader.y`, and passes
  // `textures[shader.x]`; `layers` keeps indexing `layer_ops`. `shader.w`
  // (B2b16) marks a closure program that is statically thin-wall-only, so the
  // shadow gate lets rays pass it (binary, like the fixed `fakeShadows`).
  OslResources = 30,
};
inline constexpr uint32_t kTransportBindingCount = 31;

// NRC training kernel (docs/design/43 §5.2). One threadgroup owns one Adam
// step: the first threads assemble forward/backward state for the queued
// samples, then every thread updates its slice of the parameters.
enum class NrcTrainBinding : uint32_t {
  Params = 0,
  Weights = 1,
  AdamM = 2,
  AdamV = 3,
  Samples = 4,
  Stats = 5,
};
inline constexpr uint32_t kNrcTrainBindingCount = 6;
inline constexpr uint32_t kNrcTrainWorkgroupX = 128;
// Shared host/MSL record. The MLP is 10 -> 64 -> 64 -> 3 fp32; the sample
// carries the encoded inputs and the suffix target for one probe.
inline constexpr uint32_t kNrcParamsBytes = 32;
inline constexpr uint32_t kNrcSampleBytes = 64;
inline constexpr uint32_t kNrcStatsBytes = 16;
inline constexpr uint32_t kNrcTrainBatch = 16;

// Film resolve is native MSL (`resolve_film` in src/gpu/kernels.metal). The
// enumerators are the direct MSL indices the host binds.
enum class FilmBinding : uint32_t {
  Frame = 0,
  Counts = 1,
  Film = 2,
  Samples = 3,
};
inline constexpr uint32_t kFilmBindingCount = 4;

// OV6 display handoff (`display_film` in src/gpu/kernels.metal). The kernel
// reads the resolved linear film, applies exposure + the selected display
// transform + optional Bayer dither, and writes packed RGB8. It intentionally
// owns only the kernel-settings tail; host-only layers keep the host path.
//
// F4 output upsampler (docs/design/34 §4.0j): the frame carries the output
// extent and the source film extent, and the kernel bilinearly samples the
// film when they differ. Identity extent returns the exact source texel, so
// the disabled path is bit-identical to the historical tail.
enum class DisplayBinding : uint32_t {
  Frame = 0,
  Film = 1,
  Out = 2,
  // PF6 chain buffer: one device allocation holding the work/ca images, the
  // mip ladder, the quarter-res seed/low/scratch/acc slots and the flare source
  // list. `DisplayFrame` carries float offsets into it.
  Chain = 3,
};
inline constexpr uint32_t kDisplayBindingCount = 4;
// Fixed-size chain slot table. 12 levels covers `bloom_mip_capacity`'s cap.
inline constexpr uint32_t kDisplayMaxMips = 12;
inline constexpr uint32_t kDisplayFrameBytes = 320;

// PF6/PF8 post entry points share the same direct bindings. `Mask` is the
// optional single Texture record for the CA texture pin (PF8); it is a dummy
// binding for every entry that does not read it.
enum class PostBinding : uint32_t {
  Frame = 0,
  Chain = 1,
  Mask = 2,
};
inline constexpr uint32_t kPostBindingCount = 3;
inline constexpr uint32_t kPostEntryCount = 11;

// P4 MetalFX temporal-denoise seam. The prepare entry reads the packed film
// and the optional guide buffers and writes MetalFX-format textures; the
// resolve entry reads the denoised texture and writes the packed float3
// result. Textures occupy their own MSL index space (0..4), so the manifest
// carries them after the buffer indices with stable role names.
inline constexpr uint32_t kDenoiseFrameBytes = 16;
enum class DenoisePrepareBinding : uint32_t {
  Frame = 0,
  Film = 1,
  Albedo = 2,
  Normal = 3,
  Depth = 4,
  Motion = 5,
  ColorOut = 6,
  AlbedoOut = 7,
  NormalOut = 8,
  DepthOut = 9,
  MotionOut = 10,
};
inline constexpr uint32_t kDenoisePrepareBindingCount = 11;

enum class DenoiseResolveBinding : uint32_t {
  Frame = 0,
  Out = 1,
  Denoised = 2,
};
inline constexpr uint32_t kDenoiseResolveBindingCount = 3;

// OV3.5 caustic photon trace (docs/design/36). One-dimensional dispatch;
// 64 threads per group. The `deposited` counter is a host-readback detail and
// is not part of the transport gather bindings.
inline constexpr uint32_t kCausticWorkgroupX = 64;
inline constexpr uint32_t kCausticParamsBytes = 48;
inline constexpr uint32_t kCausticPhotonBytes = 32;
// LT2 vote ring (docs/design/58 §2): `float4 position`, `uint seq`, padding.
// MSL rounds the record to its 16-byte alignment, so the shared record is
// 32 B. The atomic cursor is the separate `PhotonVoteCount` binding; vote
// records occupy slots 0..capacity-1.
inline constexpr uint32_t kPhotonVoteBytes = 32;
inline constexpr uint32_t kPhotonVoteCapacity = 262144;
// Four flattened environment records, one per ray class (docs/design/62 §4).
// `EnvRecord` is nine 16 B lanes: sky, ground, tint, horizon, background,
// advance, flags, zenith, nadir.
inline constexpr uint32_t kEnvRecordBytes = 144;
inline constexpr uint32_t kEnvAspectCount = 4;

enum class CausticTraceBinding : uint32_t {
  Params = 0,
  Frame = 1,
  Spheres = 2,
  Planes = 3,
  TriGeom = 4,
  Nodes = 5,
  TriShade = 6,
  Meshes = 7,
  Materials = 8,
  Textures = 9,
  Images = 10,
  ImageTextures = 11,
  Lights = 12,
  Photons = 13,
  Heads = 14,
  Next = 15,
  Deposited = 16,
  PhotonVotes = 17,
  PhotonVoteCount = 18,
  EnvRecords = 19,
  LayerOps = 20,
};
inline constexpr uint32_t kCausticTraceBindingCount = 21;

// Host/kernel struct sizes. MSL cannot include this header, so kernels.metal
// and device.mm each carry static_asserts; the manifest records the same
// numbers and the contract smoke test compares them.
inline constexpr uint32_t kTransportFrameBytes = 704;
// FilmFrame is 32 B: output width/height, sample_count, adaptive, film_stride,
// F3 internal scale (1/2/4), and two pads. The transport film is
// `width*scale × height*scale`; resolve_film box-averages each block.
inline constexpr uint32_t kFilmFrameBytes = 32;
// OV1 compact geometry: traversal reads TriGeom (48 B); shading reads
// TriShade (128 B) once per hit; a leaf node is 32 B.
inline constexpr uint32_t kTriGeomBytes = 48;
inline constexpr uint32_t kTriShadeBytes = 128;
inline constexpr uint32_t kNodeBytes = 32;
inline constexpr uint32_t kMaterialBytes = 224;
// P5 LayerOp: eight ints/floats, two pads, one float4 = 64 B.
inline constexpr uint32_t kLayerOpBytes = 64;
// Texture record: seven historical float4 lanes plus the Procedural noise carrier
// (`noise_a`, `noise_b`, `noise_meta`) = 10 float4 = 160 B. The carrier growth
// is the Phase 1 contract change for the Procedural noise groups.
inline constexpr uint32_t kTextureBytes = 160;
// OV3 light record (CDF upper bound, area, triangle id, kind).
inline constexpr uint32_t kLightBytes = 144;
// M0 procedural SDF record (mirrors tetopath::PlanSdf / kernels.metal OslSdf).
inline constexpr uint32_t kSdfBytes = 400;

struct BindingSpec {
  uint32_t set;
  uint32_t binding;
  uint32_t msl_index;
  const char* type;
  const char* role;
  bool optional;
  uint32_t dummy_bytes;
};

// Native MSL has no descriptor sets. `set` is 0 and `binding == msl_index`;
// the pair is the manifest's stable identity, not a Vulkan binding.
inline constexpr BindingSpec kTransportBindings[] = {
    {0, 0, 0, "Frame", "frame", false, 0},
    {0, 1, 1, "Sphere", "spheres", true, 16},
    {0, 2, 2, "Plane", "planes", true, 16},
    {0, 3, 3, "TriGeom", "tri_geom", true, 16},
    {0, 4, 4, "Node", "nodes", true, 16},
    {0, 5, 5, "TriShade", "tri_shade", true, 16},
    {0, 6, 6, "MeshRef", "meshes", true, 16},
    {0, 7, 7, "float", "accum", false, 0},
    {0, 8, 8, "Material", "materials", true, 16},
    {0, 9, 9, "Texture", "textures", true, 16},
    {0, 10, 10, "float4", "aov_geometry", true, 16},
    {0, 11, 11, "float4", "aov_surface", true, 16},
    {0, 12, 12, "float4", "adaptive", true, 16},
    {0, 13, 13, "ImageDesc", "images", true, 16},
    {0, 14, 14, "ImageTextures", "image_textures", true, 16},
    {0, 15, 15, "acceleration_structure", "acceleration", true, 16},
    {0, 16, 16, "Light", "lights", true, 16},
    {0, 17, 17, "int", "tri_light", true, 16},
    {0, 18, 18, "CausticParams", "caustic_params", false, 0},
    {0, 19, 19, "Photon", "caustic_photons", true, 16},
    {0, 20, 20, "int", "caustic_heads", true, 16},
    {0, 21, 21, "int", "caustic_next", true, 16},
    {0, 22, 22, "NrcParams", "nrc_params", false, 0},
    {0, 23, 23, "float", "nrc_weights", true, 16},
    {0, 24, 24, "NrcSample", "nrc_samples", true, 16},
    {0, 25, 25, "NrcStats", "nrc_stats", true, 16},
    {0, 26, 26, "PhotonVote", "photon_votes", true, 16},
    {0, 27, 27, "uint", "photon_vote_count", true, 16},
    {0, 28, 28, "OslSdf", "sdfs", true, 16},
    {0, 29, 29, "EnvRecord", "env_records", false, 0},
    {0, 30, 30, "argument_buffer", "osl_resources", false, 0},
};

inline constexpr BindingSpec kNrcTrainBindings[] = {
    {0, 0, 0, "NrcParams", "params", false, 0},
    {0, 1, 1, "float", "weights", false, 0},
    {0, 2, 2, "float", "adam_m", false, 0},
    {0, 3, 3, "float", "adam_v", false, 0},
    {0, 4, 4, "NrcSample", "samples", false, 0},
    {0, 5, 5, "NrcStats", "stats", false, 0},
};

inline constexpr BindingSpec kFilmBindings[] = {
    {0, 0, 0, "FilmFrame", "frame", false, 0},
    {0, 1, 1, "float4", "counts", true, 16},
    {0, 2, 2, "float", "film", false, 0},
    {0, 3, 3, "float", "samples", false, 0},
};

inline constexpr BindingSpec kDisplayBindings[] = {
    {0, 0, 0, "DisplayFrame", "frame", false, 0},
    {0, 1, 1, "float", "film", false, 0},
    {0, 2, 2, "uchar", "out", false, 0},
    {0, 3, 3, "float", "chain", true, 16},
};

inline constexpr BindingSpec kPostBindings[] = {
    {0, 0, 0, "DisplayFrame", "frame", false, 0},
    {0, 1, 1, "float", "chain", false, 0},
    {0, 2, 2, "Texture", "mask", true, 16},
};

inline constexpr BindingSpec kDenoisePrepareBindings[] = {
    {0, 0, 0, "DenoiseFrame", "frame", false, 0},
    {0, 1, 1, "float", "film", false, 0},
    {0, 2, 2, "float", "albedo", true, 16},
    {0, 3, 3, "float", "normal", true, 16},
    {0, 4, 4, "float", "depth", true, 16},
    {0, 5, 5, "float", "motion", true, 16},
    {0, 6, 6, "texture2d<half>", "color_out", false, 0},
    {0, 7, 7, "texture2d<half>", "albedo_out", false, 0},
    {0, 8, 8, "texture2d<half>", "normal_out", false, 0},
    {0, 9, 9, "texture2d<float>", "depth_out", false, 0},
    {0, 10, 10, "texture2d<half>", "motion_out", false, 0},
};

inline constexpr BindingSpec kDenoiseResolveBindings[] = {
    {0, 0, 0, "DenoiseFrame", "frame", false, 0},
    {0, 1, 1, "float", "out", false, 0},
    {0, 2, 2, "texture2d<half>", "denoised", false, 0},
};

inline constexpr BindingSpec kCausticTraceBindings[] = {
    {0, 0, 0, "CausticParams", "params", false, 0},
    {0, 1, 1, "Frame", "frame", false, 0},
    {0, 2, 2, "Sphere", "spheres", true, 16},
    {0, 3, 3, "Plane", "planes", true, 16},
    {0, 4, 4, "TriGeom", "tri_geom", true, 16},
    {0, 5, 5, "Node", "nodes", true, 16},
    {0, 6, 6, "TriShade", "tri_shade", true, 16},
    {0, 7, 7, "MeshRef", "meshes", true, 16},
    {0, 8, 8, "Material", "materials", true, 16},
    {0, 9, 9, "Texture", "textures", true, 16},
    {0, 10, 10, "ImageDesc", "images", true, 16},
    {0, 11, 11, "ImageTextures", "image_textures", true, 16},
    {0, 12, 12, "Light", "lights", true, 16},
    {0, 13, 13, "Photon", "photons", false, 0},
    {0, 14, 14, "int", "heads", false, 0},
    {0, 15, 15, "int", "next", false, 0},
    {0, 16, 16, "int", "deposited", false, 0},
    {0, 17, 17, "PhotonVote", "photon_votes", true, 16},
    {0, 18, 18, "uint", "photon_vote_count", true, 16},
    {0, 19, 19, "EnvRecord", "env_records", false, 0},
    {0, 20, 20, "LayerOp", "layer_ops", true, 16},
};

// ── shader key ──────────────────────────────────────────────────────────────
//
// A key names a requested entry and the closed feature subset it will run
// with. It is tetopath-owned: never an archive hash, offset, or vendor tag
// (docs/design/21-kernel-shader-load.md §5, D3). Unknown entries, modes,
// math variants, reserved bits, or bits the entry does not consume are loud
// errors, never a fallback.
//
// Since OV4 the key selects a compiled function-constant variant: each valid
// key has its own PSO in the registry (capped by kShaderVariantCap), and the
// feature bits both pick the constants and remain runtime gates so a stale
// host/kernel pair cannot read a buffer it did not bind.

enum class Entry : uint8_t {
  Transport = 0,
  Film = 1,
  CausticTrace = 2,
  NrcTrain = 3,
  Display = 4,
  PostSeed = 5,
  PostBloomLevel = 6,
  PostBloomAdd = 7,
  PostBox3 = 8,
  PostFlareSources = 9,
  PostFlareAdd = 10,
  PostGlareLevel = 11,
  PostGlareAccumulate = 12,
  PostGlareAdd = 13,
  PostChroma = 14,
  PostVignette = 15,
  DenoisePrepare = 16,
  DenoiseResolve = 17,
};
inline constexpr uint32_t kEntryCount = 18;

enum class Mode : uint8_t {
  PathTracing = 0,
};

enum FeatureBit : uint16_t {
  kFeatureAovGeometry = 1u << 0,  // normal/depth writes
  kFeatureAovSurface = 1u << 1,   // material/albedo writes
  kFeatureAdaptive = 1u << 2,     // adaptive gate + film count map
  kFeatureImages = 1u << 3,       // ImageDesc + MTLTexture argument buffer
  kFeatureMeshBvh = 1u << 4,      // mesh traversal
  kFeatureAll = (1u << 5) - 1,
  kFeatureReserved = 0xFFE0,      // bits 5..15: must stay clear
};

// Feature bits a given entry actually consumes. A bit outside this mask is a
// loud error, not a silently ignored variant (OV4: reject unused bits).
inline constexpr uint16_t feature_mask_for_entry(Entry e) {
  switch (e) {
    case Entry::Transport: return kFeatureAll;
    case Entry::Film: return kFeatureAdaptive;
    case Entry::CausticTrace: return kFeatureImages | kFeatureMeshBvh;
    case Entry::NrcTrain:
    case Entry::Display:
    case Entry::PostSeed:
    case Entry::PostBloomLevel:
    case Entry::PostBloomAdd:
    case Entry::PostBox3:
    case Entry::PostFlareSources:
    case Entry::PostFlareAdd:
    case Entry::PostGlareLevel:
    case Entry::PostGlareAccumulate:
    case Entry::PostGlareAdd:
    case Entry::PostChroma:
    case Entry::PostVignette:
    case Entry::DenoisePrepare:
    case Entry::DenoiseResolve: return 0;
  }
  return 0;
}

// ── function constants (OV4) ────────────────────────────────────────────────
//
// Each specialized feature has one MSL `[[function_constant(n)]]` boolean.
// The index is the compiled-in constant index; src/gpu/entries.json declares
// the subset each entry is built with, device.mm sets exactly those values
// from the feature bits, and the manifest generator checks the names/indices
// against the scalars below. Feature bits stay the key currency: a constant is
// on exactly when its bit is set.
inline constexpr uint32_t kFcAovGeometry = 0;
inline constexpr uint32_t kFcAovSurface = 1;
inline constexpr uint32_t kFcAdaptive = 2;
inline constexpr uint32_t kFcImages = 3;
inline constexpr uint32_t kFcMeshBvh = 4;
inline constexpr uint32_t kFunctionConstantCount = 5;

inline constexpr const char* kFcNameAovGeometry = "aov_geometry";
inline constexpr const char* kFcNameAovSurface = "aov_surface";
inline constexpr const char* kFcNameAdaptive = "adaptive";
inline constexpr const char* kFcNameImages = "images";
inline constexpr const char* kFcNameMeshBvh = "mesh_bvh";

inline constexpr const char* kFunctionConstantNames[kFunctionConstantCount] = {
    kFcNameAovGeometry, kFcNameAovSurface, kFcNameAdaptive,
    kFcNameImages,      kFcNameMeshBvh,
};
inline constexpr uint16_t kFunctionConstantFeatures[kFunctionConstantCount] = {
    kFeatureAovGeometry, kFeatureAovSurface, kFeatureAdaptive,
    kFeatureImages,      kFeatureMeshBvh,
};

// Hard cap on compiled variants per entry. The closed transport space is
// 2^5 = 32 keys; the cap is the guard against a future bit family turning
// that into a compile-time explosion (docs/design/34 §4 OV4 risk). Exceeding
// it is a loud error, never a fallback to a previous variant.
inline constexpr uint32_t kShaderVariantCap = 32;

// OV4b: one `texture2d<float>` handle per plan image in the argument buffer
// bound at the ImageTextures slot. The MSL array size must match; the contract
// smoke test checks the `TETOPATH_MAX_IMAGES` define in kernels.metal. More
// images than this is a loud error, never a silent manual fallback.
// O4 Stage A texture transport caps (docs/design/29 §5.5). The emitter
// refuses more than `kMaxOslTextures` unique bindings per program; the
// `OslResources` pointer array has one entry per plan program, and the plan
// loader refuses a larger program set before dispatch. `kernels.metal`
// declares the same literals as `TETOPATH_MAX_OSL_TEXTURES` /
// `TETOPATH_MAX_OSL_PROGRAMS`; the contract gate pins them.
inline constexpr uint32_t kMaxOslTextures = 8;
inline constexpr uint32_t kMaxOslPrograms = 64;
inline constexpr uint32_t kMaxImageTextures = 64;
// Realistic-lens prescription cap (design 25 §6g). `kernels.metal` declares
// `TETOPATH_MAX_LENS_SURFACES` and `device.mm` mirrors it in `GFrame`.
inline constexpr uint32_t kMaxLensSurfaces = 10;

// O2 `printf` debug ring (docs/design/29-osl-gpu-compiler.md O2, docs/design/29 §3). The
// generated MSL appends one record per call to a bounded device ring; the host
// formats the scalar slots from emitter site metadata. `kernels.metal`
// declares the same literals as `TETOPATH_OSL_PRINT_RING_CAPACITY` /
// `TETOPATH_OSL_PRINT_MAX_ARGS`; the contract gate pins them. A record is
// `16 + 4 * kOslPrintMaxArgs` bytes (80 B at the cap of 16).
inline constexpr uint32_t kOslPrintRingCapacity = 4096;
inline constexpr uint32_t kOslPrintMaxArgs = 16;

inline constexpr uint64_t kKeyFnvOffset = 0xCBF29CE484222325ull;
inline constexpr uint64_t kKeyFnvPrime = 0x100000001B3ull;

struct ShaderKey {
  uint8_t entry = uint8_t(Entry::Transport);
  uint8_t mode = uint8_t(Mode::PathTracing);
  uint16_t features = 0;
  uint8_t math = 0;  // 0 strict; fast-math variants are not built
  uint8_t reserved[3] = {0, 0, 0};

  // nullptr when the key can be built; otherwise a stable reason string.
  const char* invalid_reason() const {
    if (entry >= kEntryCount) return "unknown entry";
    if (mode != uint8_t(Mode::PathTracing)) return "unbuilt mode";
    if (math != 0) return "unbuilt math variant";
    if ((features & kFeatureReserved) != 0) return "reserved feature bit set";
    if (reserved[0] || reserved[1] || reserved[2]) return "reserved key byte set";
    if ((features & ~feature_mask_for_entry(Entry(entry))) != 0)
      return "feature bit unused by entry";
    return nullptr;
  }

  bool valid() const { return invalid_reason() == nullptr; }

  const char* name() const {
    switch (Entry(entry)) {
      case Entry::Transport: return kTransportEntry;
      case Entry::Film: return kFilmEntry;
      case Entry::CausticTrace: return kCausticTraceEntry;
      case Entry::NrcTrain: return kNrcTrainEntry;
      case Entry::Display: return kDisplayEntry;
      case Entry::PostSeed: return kPostSeedEntry;
      case Entry::PostBloomLevel: return kPostBloomLevelEntry;
      case Entry::PostBloomAdd: return kPostBloomAddEntry;
      case Entry::PostBox3: return kPostBox3Entry;
      case Entry::PostFlareSources: return kPostFlareSourcesEntry;
      case Entry::PostFlareAdd: return kPostFlareAddEntry;
      case Entry::PostGlareLevel: return kPostGlareLevelEntry;
      case Entry::PostGlareAccumulate: return kPostGlareAccumulateEntry;
      case Entry::PostGlareAdd: return kPostGlareAddEntry;
      case Entry::PostChroma: return kPostChromaEntry;
      case Entry::PostVignette: return kPostVignetteEntry;
      case Entry::DenoisePrepare: return kDenoisePrepareEntry;
      case Entry::DenoiseResolve: return kDenoiseResolveEntry;
    }
    return nullptr;
  }

  // FNV-1a 64 over the 8 key bytes; stable across processes and builds.
  constexpr uint64_t hash() const {
    const uint8_t bytes[8] = {
        entry, mode, uint8_t(features), uint8_t(features >> 8),
        math,  reserved[0], reserved[1], reserved[2],
    };
    uint64_t h = kKeyFnvOffset;
    for (uint8_t b : bytes) {
      h ^= b;
      h *= kKeyFnvPrime;
    }
    return h;
  }
};

inline constexpr ShaderKey default_key(Entry e) {
  ShaderKey k;
  k.entry = uint8_t(e);
  return k;
}

}  // namespace tetopath::shader
