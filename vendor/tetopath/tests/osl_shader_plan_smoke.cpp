// tetopath — O4 OslShader item/plan gate (docs/design/29 §8, docs/design/29-osl-gpu-compiler.md
// O4).
//
// Hermetic: reads the committed hand-authored surface `.oso`, builds a scene
// document with an `OslShader` item linked into a `Material.osl`, and checks
// plan-time compilation, parameter reflection/packing, program dedupe, and the
// named errors. When a Metal device is available it also dispatches the plan's
// own parameter block through the Stage A probe, proving the plan layout and
// the emitter ABI agree.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "tetopath/gpu.h"
#include "tetopath/osl_program.h"
#include "tetopath/osl_sdf.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "tetopath/shader_gpu.h"

using namespace tetopath;

namespace {

int checks = 0;

void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

Channel flt(double value) {
  Channel channel;
  channel.type = Channel::kFloat;
  channel.f = value;
  return channel;
}

Channel integer(long long value) {
  Channel channel;
  channel.type = Channel::kInt;
  channel.i = value;
  return channel;
}

Channel str(std::string value) {
  Channel channel;
  channel.type = Channel::kString;
  channel.s = std::move(value);
  return channel;
}

Channel color(double x, double y, double z) {
  Channel channel;
  channel.type = Channel::kColor;
  channel.v = {x, y, z};
  return channel;
}

std::string read_text(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

constexpr const char* kFixture = "tests/osl/fixtures/surface_stage_a.oso";
constexpr const char* kTextureFixture = "tests/osl/fixtures/texture_surface_a.oso";
constexpr const char* kTexture3dFixture =
    "tests/osl/fixtures/texture3d_surface_a.oso";
constexpr const char* kTextureInfoFixture =
    "tests/osl/fixtures/texture_info_surface_a.oso";
constexpr const char* kStructFixture = "tests/osl/fixtures/struct_param.oso";
constexpr const char* kVolumeFixture = "build/osl_texture3d_volume.tvox";

// Write the `.tvox` volume named by `texture3d_surface_a.osl`. The fixture
// maps object P through 0.5*P+0.5, so the 4x4x4 gradient spans the sphere.
bool write_volume(const std::string& path) {
  const int size = 4;
  std::vector<unsigned char> bytes;
  const char magic[] = "TETOPATH-VOX 1\n";
  bytes.insert(bytes.end(), magic, magic + sizeof(magic) - 1);
  char header[96];
  const int header_size = std::snprintf(header, sizeof(header), "%d %d %d 4\n",
                                        size, size, size);
  bytes.insert(bytes.end(), header, header + header_size);
  auto put = [&bytes](float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    bytes.push_back(static_cast<unsigned char>(bits & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 8) & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 16) & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 24) & 0xffu));
  };
  for (int z = 0; z < size; ++z)
    for (int y = 0; y < size; ++y)
      for (int x = 0; x < size; ++x) {
        put(0.05f + 0.9f * float(x) / float(size - 1));
        put(0.05f + 0.9f * float(y) / float(size - 1));
        put(0.05f + 0.9f * float(z) / float(size - 1));
        put(1.0f);
      }
  std::ofstream file(path, std::ios::binary);
  if (!file) return false;
  file.write(reinterpret_cast<const char*>(bytes.data()),
             std::streamsize(bytes.size()));
  return static_cast<bool>(file);
}

// One OslShader + Material + Sphere. `gain < 0` leaves the parameter
// unauthored so the .oso default must be used.
struct SceneParts {
  uint64_t shader = 0;
  uint64_t material = 0;
  uint64_t sphere = 0;
};

SceneParts add_osl_material(Scene* scene, uint64_t base_id,
                            const std::string& name, bool inline_source,
                            double gain, double tint = 0.25,
                            bool author_gain = true) {
  SceneParts parts{base_id, base_id + 1, base_id + 2};
  auto& shader = scene->add(parts.shader, "OslShader", name);
  shader.channel("role") = str("surface");
  if (inline_source) {
    shader.channel("sourceInline") = str(read_text(kFixture));
  } else {
    shader.channel("source") = str(kFixture);
  }
  if (author_gain) shader.channel("param.gain") = flt(gain);
  shader.channel("param.tint") = color(tint, tint * 2.0, tint * 3.0);
  shader.channel("param.rough") = flt(0.7);

  auto& material = scene->add(parts.material, "Material", name + " material");
  material.channel("model") = str("Specular");
  material.channel("albedo") = color(0.1, 0.2, 0.3);
  material.channel("roughness") = flt(0.9);

  auto& sphere = scene->add(parts.sphere, "Sphere", name + " sphere");
  sphere.channel("radius") = flt(1.0);
  sphere.channel("materialId") = integer(static_cast<long long>(parts.material));

  scene->links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
  scene->rebuild_index();
  return parts;
}

// One OslShader + Material + Mandelbulb `OslSdf`. The SDF names its material
// by tag, so an SDF and a mesh wearing the same tag resolve the same surface
// (the packet's `OslSdf.material` channel). Used by the SDF+OSL Metal gate.
struct SdfOslParts {
  uint64_t shader = 0;
  uint64_t material = 0;
  uint64_t sdf = 0;
};

SdfOslParts add_osl_sdf(Scene* scene, uint64_t base_id, const std::string& name) {
  SdfOslParts parts{base_id, base_id + 1, base_id + 2};
  auto& shader = scene->add(parts.shader, "OslShader", name + " shader");
  shader.channel("role") = str("surface");
  shader.channel("source") = str(kFixture);
  shader.channel("param.gain") = flt(2.0);
  shader.channel("param.tint") = color(0.25, 0.5, 0.75);
  shader.channel("param.rough") = flt(0.7);

  auto& material = scene->add(parts.material, "Material", name + " material");
  material.channel("model") = str("Specular");
  material.channel("albedo") = color(0.1, 0.2, 0.3);
  material.channel("roughness") = flt(0.9);

  auto& sdf = scene->add(parts.sdf, "OslSdf", name);
  sdf.channel("program") = integer(kSdfMandelbulbProgram);
  sdf.channel("boundsMin") = color(-1.5, -1.5, -1.5);
  sdf.channel("boundsMax") = color(1.5, 1.5, 1.5);
  sdf.channel("epsilon") = flt(1e-3);
  sdf.channel("maxSteps") = integer(256);
  sdf.channel("maxDistance") = flt(20.0);
  sdf.channel("power") = flt(8.0);
  sdf.channel("iterations") = integer(10);
  sdf.channel("center") = color(0.0, 0.0, 0.0);
  sdf.channel("scale") = flt(1.0);
  sdf.channel("bailout") = flt(2.0);
  sdf.channel("material") = str(name + " material");

  scene->links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
  scene->rebuild_index();
  return parts;
}
// (`param.Cin.rgb`, `param.Cin.a`), linked into a Material. The aggregate
// `Cin` is a container and owns no channel.
SceneParts add_struct_osl_material(Scene* scene, uint64_t base_id,
                                   const std::string& name) {
  SceneParts parts{base_id, base_id + 1, base_id + 2};
  auto& shader = scene->add(parts.shader, "OslShader", name);
  shader.channel("role") = str("surface");
  shader.channel("source") = str(kStructFixture);
  shader.channel("param.Cin.rgb") = color(0.9, 0.8, 0.7);
  shader.channel("param.Cin.a") = flt(0.5);
  shader.channel("param.Gain") = flt(2.0);

  auto& material = scene->add(parts.material, "Material", name + " material");
  material.channel("model") = str("Specular");
  material.channel("albedo") = color(0.1, 0.2, 0.3);
  material.channel("roughness") = flt(0.9);

  auto& sphere = scene->add(parts.sphere, "Sphere", name + " sphere");
  sphere.channel("radius") = flt(1.0);
  sphere.channel("materialId") = integer(static_cast<long long>(parts.material));

  scene->links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
  scene->rebuild_index();
  return parts;
}

// One OslShader that samples a committed 2D image into albedo, linked into a
// Material. The image is a small checker so the shaded pixels differ from the
// fixed-path control by far more than the transport noise floor.
SceneParts add_textured_osl_material(Scene* scene, uint64_t base_id,
                                     const std::string& name) {
  SceneParts parts{base_id, base_id + 1, base_id + 2};
  auto& shader = scene->add(parts.shader, "OslShader", name);
  shader.channel("role") = str("surface");
  shader.channel("source") = str(kTextureFixture);

  auto& material = scene->add(parts.material, "Material", name + " material");
  material.channel("model") = str("Specular");
  material.channel("albedo") = color(0.1, 0.2, 0.3);
  material.channel("roughness") = flt(0.9);

  auto& sphere = scene->add(parts.sphere, "Sphere", name + " sphere");
  sphere.channel("radius") = flt(1.0);
  sphere.channel("materialId") = integer(static_cast<long long>(parts.material));

  scene->links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
  scene->rebuild_index();
  return parts;
}

// One OslShader that samples a committed `.tvox` volume through `texture3d`.
// The volume is a spatial gradient so the transport upload is observable.
SceneParts add_textured3d_osl_material(Scene* scene, uint64_t base_id,
                                       const std::string& name) {
  SceneParts parts{base_id, base_id + 1, base_id + 2};
  auto& shader = scene->add(parts.shader, "OslShader", name);
  shader.channel("role") = str("surface");
  shader.channel("source") = str(kTexture3dFixture);

  auto& material = scene->add(parts.material, "Material", name + " material");
  material.channel("model") = str("Specular");
  material.channel("albedo") = color(0.1, 0.2, 0.3);
  material.channel("roughness") = flt(0.9);

  auto& sphere = scene->add(parts.sphere, "Sphere", name + " sphere");
  sphere.channel("radius") = flt(1.0);
  sphere.channel("materialId") = integer(static_cast<long long>(parts.material));

  scene->links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
  scene->rebuild_index();
  return parts;
}

// One OslShader that folds gettextureinfo metadata into albedo and never
// samples an image. It proves the plan-time metadata resolver is wired and
// that a metadata-only program adds no texture bindings to the transport.
SceneParts add_texture_info_osl_material(Scene* scene, uint64_t base_id,
                                         const std::string& name) {
  SceneParts parts{base_id, base_id + 1, base_id + 2};
  auto& shader = scene->add(parts.shader, "OslShader", name);
  shader.channel("role") = str("surface");
  shader.channel("source") = str(kTextureInfoFixture);

  auto& material = scene->add(parts.material, "Material", name + " material");
  material.channel("model") = str("Specular");
  material.channel("albedo") = color(0.1, 0.2, 0.3);
  material.channel("roughness") = flt(0.9);

  auto& sphere = scene->add(parts.sphere, "Sphere", name + " sphere");
  sphere.channel("radius") = flt(1.0);
  sphere.channel("materialId") = integer(static_cast<long long>(parts.material));

  scene->links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
  scene->rebuild_index();
  return parts;
}

// Minimal camera + key/fill rig for the GPU dispatch check. The sphere and
// material come from add_osl_material(); these ids are far above its base.
void add_render_rig(Scene* scene, uint64_t base_id) {
  auto& camera = scene->add(base_id, "Camera", "camera");
  camera.channel("position") = color(0.0, 0.0, 3.0);
  camera.channel("target") = color(0.0, 0.0, 0.0);
  camera.channel("fov") = flt(40.0);
  camera.channel("fStop") = flt(0.0);

  auto& sun = scene->add(base_id + 1, "SunLight", "sun");
  sun.channel("direction") = color(0.35, -1.0, -0.4);
  sun.channel("color") = color(1.0, 1.0, 1.0);
  sun.channel("intensity") = flt(3.0);

  auto& sky = scene->add(base_id + 2, "SkyLight", "sky");
  sky.channel("skyColor") = color(0.2, 0.3, 0.5);
  sky.channel("groundColor") = color(0.03, 0.03, 0.035);
  sky.channel("intensity") = flt(0.5);
  scene->rebuild_index();
}

bool build(const Scene& scene, EnginePlan* plan, std::string* err) {
  *err = "";
  build_engine_plan(scene, "", plan, err);
  return plan->error.empty() && err->empty();
}

bool build_error(Scene* scene, const std::string& expected) {
  EnginePlan plan;
  std::string err;
  build_engine_plan(*scene, "", &plan, &err);
  if (plan.error.empty() && err.empty()) {
    ok(false, "expected a plan error naming '" + expected + "'");
    return false;
  }
  const std::string& message = plan.error.empty() ? err : plan.error;
  ok(message.find(expected) != std::string::npos,
     "error names '" + expected + "': " + message);
  return true;
}

double packed_float(const std::vector<uint8_t>& block, int offset) {
  float value = 0;
  std::memcpy(&value, block.data() + offset, sizeof(value));
  return double(value);
}

bool close(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps;
}

}  // namespace

int main() {
  // ── plan role: compile, reflect, pack ───────────────────────────────────
  {
    Scene scene;
    add_osl_material(&scene, 10, "stage_a", false, 2.0);
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "OslShader scene builds a plan: " + err);
    ok(plan.materials.size() == 1, "one resolved material");
    ok(plan.osl_programs.size() == 1, "one compiled OSL program");
    const PlanMaterial& material = plan.materials[0];
    ok(material.osl_program == 0, "material indexes the OSL program");
    ok(material.osl && material.osl == plan.osl_programs[0],
       "material shares the plan program");
    ok(material.model == kMaterialSpecular,
       "Stage A does not change the authored BRDF model");

    const PlanOslProgram& program = *plan.osl_programs[0];
    ok(program.role == "surface", "role is surface");
    ok(program.entry_name.rfind("osl_shade_", 0) == 0,
       "entry is osl_shade_<hash>");
    ok(program.link_entry.rfind("osl_link_", 0) == 0,
       "link entry is osl_link_<hash>");
    ok(program.link_entry.size() == std::string("osl_link_").size() +
                                       program.token.size(),
       "link entry carries the same content hash");
    ok(program.token.size() == 16, "content token is 16 hex digits");
    ok(program.slots.size() == 6, "six Stage A slots reflected");
    ok(program.slot_mask == kOslSurfaceAllSlots,
       "slot mask covers the fixture outputs");
    ok(program.param_block_bytes == 48,
       "parameter block keeps MSL alignment (got " +
           std::to_string(program.param_block_bytes) + ")");
    ok(program.msl_source.find("struct OslSurface") != std::string::npos,
       "MSL source carries the fixed result ABI");
    ok(program.manifest_json.find("\"slot_mask\": 63") != std::string::npos,
       "manifest records the slot mask");
    ok(program.params.size() == 3, "three reflected parameters");
    ok(program.params[0].name == "gain" && program.params[0].offset == 0 &&
           program.params[0].bytes == 4,
       "gain is the first 4-byte parameter");
    ok(program.params[1].name == "tint" && program.params[1].offset == 16 &&
           program.params[1].bytes == 16,
       "tint is the aligned float3 parameter (MSL size 16)");
    ok(program.params[2].name == "rough" && program.params[2].offset == 32 &&
           program.params[2].bytes == 4,
       "rough follows tint");
    ok(close(packed_float(program.param_block, 0), 2.0), "gain packs");
    ok(close(packed_float(program.param_block, 16), 0.25) &&
           close(packed_float(program.param_block, 20), 0.5) &&
           close(packed_float(program.param_block, 24), 0.75),
       "tint packs as three floats");
    ok(close(packed_float(program.param_block, 32), 0.7), "rough packs");
    ok(program.source_path == kFixture, "plan keeps the resolved source path");
    ok(program.source_hash == program.token, "source hash and token agree");

    // The CPU oracle has no OSL interpreter; the Metal transport is the only
    // path that dispatches the compiled program (design/29 §0).
    std::vector<float> rgb;
    RenderStats render_stats;
    std::string render_error;
    ok(!render_core(scene, RenderOptions{}, &rgb, &render_stats,
                    &render_error),
       "CPU transport refuses an OSL material");
    ok(render_error.find("Metal-only") != std::string::npos,
       "refusal names the Metal-only CPU gap: " + render_error);
    for (size_t i = 0; i < program.slots.size(); ++i) {
      static const char* expected[6] = {
          "albedo", "roughness", "f0", "transmission", "emission_color",
          "emission_weight"};
      ok(program.slots[i] == expected[i], "slot order is the closed ABI");
    }

    // The plan's own packed block drives the Stage A probe. This is the
    // transport hand-off the GPU path will use; a mismatch here means the
    // manifest layout and the item packing disagree.
    GpuOslSurfaceSample sample{};
    sample.P[0] = 0.2f;
    sample.P[1] = -0.3f;
    sample.P[2] = 0.25f;
    sample.N[1] = 1.0f;
    sample.Ng[1] = 1.0f;
    sample.I[2] = -1.0f;
    sample.u = 0.4f;
    sample.v = 0.6f;
    sample.time = 0.0f;
    GpuOslSurfaceProgram gpu;
    gpu.source = program.msl_source;
    gpu.entry_name = program.entry_name;
    gpu.params_struct = program.params_struct;
    gpu.result_struct = program.result_struct;
    gpu.token = program.token;
    OslSurfaceValues values;
    GpuOslSurfaceTiming timing;
    std::string gpu_error;
    const bool dispatched = gpu_osl_surface_eval(
        gpu, program.param_block.data(), program.param_block.size(), &sample, 1,
        &values, &timing, &gpu_error);
    if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
      std::printf("osl_shader_plan_smoke: no Metal device; probe skipped\n");
    } else {
      ok(dispatched, "plan parameter block dispatches: " + gpu_error);
      ok(values.mask == kOslSurfaceAllSlots, "dispatch reports every slot");
      ok(close(values.roughness, 0.8, 1e-5),
         "authored rough reaches the shader");
      ok(close(values.emission_weight, 1.0, 1e-5),
         "authored gain reaches the shader");
      ok(close(values.albedo.x, 0.52, 1e-5) &&
             close(values.albedo.y, 1.02, 1e-5) &&
             close(values.albedo.z, 1.52, 1e-5),
         "authored tint/gain reach the shader");
    }

    // Per-hit transport dispatch: Metal links the plan program into the
    // visible-function table and the path kernel applies the Stage A slots.
    // The control scene is the same material with the `osl` link removed, so
    // the only difference is the program evaluation.
    {
      Scene gpu_scene;
      add_osl_material(&gpu_scene, 30, "dispatch", false, 2.0);
      add_render_rig(&gpu_scene, 100);
      RenderOptions gpu_opts;
      gpu_opts.spp = 4;
      gpu_opts.resolution_over = "8x8";
      std::vector<float> osl_image;
      RenderStats osl_stats;
      std::string osl_error;
      const bool rendered = gpu_render(gpu_scene, gpu_opts, &osl_image,
                                       &osl_stats, &osl_error);
      if (!rendered &&
          osl_error.find("no Metal device") != std::string::npos) {
        std::printf("osl_shader_plan_smoke: no Metal device; dispatch skipped\n");
      } else {
        ok(rendered, "OSL material renders on Metal: " + osl_error);
        ok(osl_stats.backend == "metal", "OSL transport uses Metal");

        Scene control = clone_scene(gpu_scene);
        control.links.clear();
        control.rebuild_index();
        EnginePlan control_plan;
        std::string control_error;
        ok(build(control, &control_plan, &control_error) &&
               control_plan.osl_programs.empty(),
           "control scene has no OSL program: " + control_error);

        std::vector<float> control_image;
        RenderStats control_stats;
        std::string control_render_error;
        ok(gpu_render(control, gpu_opts, &control_image, &control_stats,
                      &control_render_error),
           "control material renders on Metal: " + control_render_error);
        ok(osl_image.size() == control_image.size() &&
               osl_image.size() == 8u * 8u * 3u,
           "dispatch and control images have the same extent");

        double osl_mean = 0.0;
        double control_mean = 0.0;
        double delta = 0.0;
        for (size_t i = 0; i < osl_image.size(); ++i) {
          osl_mean += osl_image[i];
          control_mean += control_image[i];
          delta += std::fabs(double(osl_image[i]) - double(control_image[i]));
        }
        const double count = double(osl_image.size());
        osl_mean /= count;
        control_mean /= count;
        delta /= count;
        ok(std::isfinite(osl_mean) && std::isfinite(control_mean),
           "both transport images are finite");
        ok(osl_mean > 0.0 && control_mean > 0.0,
           "both transport images are non-black");
        ok(delta > 1e-3,
           "OSL slots change the shaded pixels (mean |delta| " +
               std::to_string(delta) + ")");
      }
    }
  }

  // ── SDF + OSL: the plan carries the program, Metal shades the field ─────
  {
    Scene scene;
    add_osl_sdf(&scene, 30, "sdfosl");
    add_render_rig(&scene, 100);
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "SDF+OSL scene builds a plan: " + err);
    ok(plan.sdfs.size() == 1, "plan carries the SDF");
    ok(plan.osl_programs.size() == 1, "the SDF's material compiles its OSL");
    const PlanSdf& sdf = plan.sdfs[0];
    ok(sdf.material >= 0, "the SDF resolves its material slot");
    ok(plan.materials[size_t(sdf.material)].osl_program == 0,
       "the SDF material indexes the OSL program");
    ok(plan.materials[size_t(sdf.material)].osl != nullptr,
       "the SDF material owns the compiled program");

    // The CPU oracle has no OSL interpreter, so an SDF wearing OSL is a named
    // refusal there too, not a silent clay fallback.
    std::vector<float> cpu_rgb;
    RenderStats cpu_stats;
    std::string cpu_error;
    ok(!render_core(scene, RenderOptions{}, &cpu_rgb, &cpu_stats, &cpu_error),
       "CPU transport refuses an OSL-shaded SDF");
    ok(cpu_error.find("Metal-only") != std::string::npos,
       "SDF refusal names the Metal-only CPU gap: " + cpu_error);

    // Metal: the SDF picture must change when the OSL surface writes albedo.
    // The control is the same field with the `osl` link removed.
    RenderOptions opts;
    opts.spp = 4;
    opts.resolution_over = "8x8";
    std::vector<float> osl_image;
    RenderStats osl_stats;
    std::string osl_error;
    const bool rendered = gpu_render(scene, opts, &osl_image, &osl_stats,
                                     &osl_error);
    if (!rendered && osl_error.find("no Metal device") != std::string::npos) {
      std::printf("osl_shader_plan_smoke: no Metal device; SDF dispatch skipped\n");
    } else {
      ok(rendered, "OSL-shaded SDF renders on Metal: " + osl_error);
      ok(osl_stats.backend == "metal", "SDF OSL transport uses Metal");

      Scene control = clone_scene(scene);
      control.links.clear();
      control.rebuild_index();
      EnginePlan control_plan;
      std::string control_error;
      ok(build(control, &control_plan, &control_error) &&
             control_plan.osl_programs.empty(),
         "SDF control scene has no OSL program: " + control_error);

      std::vector<float> control_image;
      RenderStats control_stats;
      std::string control_render_error;
      ok(gpu_render(control, opts, &control_image, &control_stats,
                    &control_render_error),
         "control SDF renders on Metal: " + control_render_error);
      ok(osl_image.size() == control_image.size() &&
             osl_image.size() == 8u * 8u * 3u,
         "SDF OSL and control images have the same extent");

      double osl_mean = 0.0;
      double control_mean = 0.0;
      double delta = 0.0;
      for (size_t i = 0; i < osl_image.size(); ++i) {
        osl_mean += osl_image[i];
        control_mean += control_image[i];
        delta += std::fabs(double(osl_image[i]) - double(control_image[i]));
      }
      const double count = double(osl_image.size());
      osl_mean /= count;
      control_mean /= count;
      delta /= count;
      ok(std::isfinite(osl_mean) && std::isfinite(control_mean),
         "both SDF transport images are finite");
      ok(osl_mean > 0.0 && control_mean > 0.0,
         "both SDF transport images are non-black");
      ok(delta > 1e-3,
         "OSL slots change the SDF pixels (mean |delta| " +
             std::to_string(delta) + ")");
    }
  }

  // ── dotted struct parameters plan as their fields ───────────────────────
  {
    Scene scene;
    add_struct_osl_material(&scene, 40, "struct_param");
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err),
       "struct-parameter scene builds a plan: " + err);
    ok(plan.osl_programs.size() == 1, "one struct-parameter program");
    const PlanOslProgram& program = *plan.osl_programs[0];
    ok(program.params.size() == 3,
       "the aggregate is not a transported parameter (got " +
           std::to_string(program.params.size()) + ")");
    ok(program.params[0].name == "Cin.rgb" &&
           program.params[0].type == "color" &&
           program.params[0].offset == 0 && program.params[0].bytes == 16,
       "Cin.rgb reflects as the first aligned color field");
    ok(program.params[1].name == "Cin.a" && program.params[1].type == "float" &&
           program.params[1].offset == 16 && program.params[1].bytes == 4,
       "Cin.a reflects as the float field after rgb");
    ok(program.params[2].name == "Gain" && program.params[2].offset == 20,
       "Gain follows the struct fields");
    ok(program.param_block_bytes == 32,
       "struct parameter block keeps float3 alignment (got " +
           std::to_string(program.param_block_bytes) + ")");
    ok(close(packed_float(program.param_block, 0), 0.9) &&
           close(packed_float(program.param_block, 4), 0.8) &&
           close(packed_float(program.param_block, 8), 0.7),
       "authored Cin.rgb packs through the dotted channel");
    ok(close(packed_float(program.param_block, 16), 0.5),
       "authored Cin.a packs through the dotted channel");
    ok(close(packed_float(program.param_block, 20), 2.0),
       "authored Gain packs after the struct fields");
  }

  // ── string filename parameters stay out of the constant block ──────────
  {
    Scene scene;
    auto& shader = scene.add(50, "OslShader", "string_param");
    shader.channel("role") = str("surface");
    shader.channel("source") =
        str("tests/osl/fixtures/string_param_texture.oso");
    scene.rebuild_index();

    std::shared_ptr<const PlanOslProgram> program;
    std::string err;
    ok(build_osl_program(scene, *scene.get(50), "", &program, &err),
       "string-parameter scene builds a plan: " + err);
    ok(program && program->params.size() == 1,
       "string parameter is reflected once");
    ok(program->params[0].name == "filename" &&
           program->params[0].type == "string" &&
           program->params[0].offset == 0 && program->params[0].bytes == 0,
       "string parameter has no constant-block offset/size");
    ok(program->param_block_bytes == 4,
       "a string-only parameter block is just the inert pad");
    ok(program->textures.size() == 1 &&
           program->textures[0].param == "filename",
       "texture binding records the string parameter");
    ok(program->textures[0].path ==
           "tests/osl/fixtures/texture_grid.ppm",
       "unauthored filename resolves from the .oso default");
    ok(program->textures[0].image.width == 4 &&
           program->textures[0].image.height == 4,
       "the resolved default image loads");
  }

  // ── textured Stage A program reaches the transport ─────────────────────
  {
    Scene scene;
    add_textured_osl_material(&scene, 200, "texture");
    add_render_rig(&scene, 300);

    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "textured OslShader builds a plan: " + err);
    ok(plan.osl_programs.size() == 1 &&
           plan.osl_programs[0]->textures.size() == 1,
       "plan carries the resolved texture binding");
    ok(!plan.osl_programs.empty() &&
           !plan.osl_programs[0]->link_entry.empty(),
       "textured program has the transport link wrapper");

    RenderOptions gpu_opts;
    gpu_opts.spp = 4;
    gpu_opts.resolution_over = "8x8";
    std::vector<float> osl_image;
    RenderStats osl_stats;
    std::string osl_error;
    const bool rendered =
        gpu_render(scene, gpu_opts, &osl_image, &osl_stats, &osl_error);
    if (!rendered && osl_error.find("no Metal device") != std::string::npos) {
      std::printf("osl_shader_plan_smoke: no Metal device; texture dispatch "
                  "skipped\n");
    } else {
      ok(rendered, "textured OSL material renders on Metal: " + osl_error);
      ok(osl_stats.backend == "metal", "textured OSL transport uses Metal");

      Scene control = clone_scene(scene);
      control.links.clear();
      control.rebuild_index();
      EnginePlan control_plan;
      std::string control_error;
      ok(build(control, &control_plan, &control_error) &&
             control_plan.osl_programs.empty(),
         "texture control scene has no OSL program: " + control_error);

      std::vector<float> control_image;
      RenderStats control_stats;
      std::string control_render_error;
      ok(gpu_render(control, gpu_opts, &control_image, &control_stats,
                    &control_render_error),
         "texture control material renders on Metal: " + control_render_error);
      ok(osl_image.size() == control_image.size() &&
             osl_image.size() == 8u * 8u * 3u,
         "textured dispatch and control images have the same extent");

      double delta = 0.0;
      bool finite = true;
      for (size_t i = 0; i < osl_image.size(); ++i) {
        finite = finite && std::isfinite(osl_image[i]) &&
                 std::isfinite(control_image[i]);
        delta += std::fabs(double(osl_image[i]) - double(control_image[i]));
      }
      delta /= double(osl_image.size());
      ok(finite, "textured and control transport images are finite");
      ok(delta > 1e-3,
         "sampled OSL texture changes the shaded pixels (mean |delta| " +
             std::to_string(delta) + ")");
    }
  }

  // ── 3D volume reaches the transport ────────────────────────────────────
  {
    ok(write_volume(kVolumeFixture),
       "write the transport .tvox volume fixture");

    Scene scene;
    add_textured3d_osl_material(&scene, 250, "volume");
    add_render_rig(&scene, 350);

    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "3D textured OslShader builds a plan: " +
                                       err);
    ok(plan.osl_programs.size() == 1 &&
           plan.osl_programs[0]->textures.size() == 1,
       "plan carries the resolved 3D texture binding");
    ok(!plan.osl_programs.empty() &&
           plan.osl_programs[0]->textures[0].kind == 1 &&
           plan.osl_programs[0]->textures[0].image.depth == 4 &&
           plan.osl_programs[0]->textures[0].image.rgba.size() ==
               4u * 4u * 4u * 4u,
       "plan loads the volume extent and pixels");

    RenderOptions gpu_opts;
    gpu_opts.spp = 4;
    gpu_opts.resolution_over = "8x8";
    std::vector<float> osl_image;
    RenderStats osl_stats;
    std::string osl_error;
    const bool rendered =
        gpu_render(scene, gpu_opts, &osl_image, &osl_stats, &osl_error);
    if (!rendered && osl_error.find("no Metal device") != std::string::npos) {
      std::printf("osl_shader_plan_smoke: no Metal device; 3D texture "
                  "dispatch skipped\n");
    } else {
      ok(rendered, "3D textured OSL material renders on Metal: " + osl_error);
      ok(osl_stats.backend == "metal", "3D textured OSL transport uses Metal");

      Scene control = clone_scene(scene);
      control.links.clear();
      control.rebuild_index();
      EnginePlan control_plan;
      std::string control_error;
      ok(build(control, &control_plan, &control_error) &&
             control_plan.osl_programs.empty(),
         "volume control scene has no OSL program: " + control_error);

      std::vector<float> control_image;
      RenderStats control_stats;
      std::string control_render_error;
      ok(gpu_render(control, gpu_opts, &control_image, &control_stats,
                    &control_render_error),
         "volume control material renders on Metal: " +
             control_render_error);
      ok(osl_image.size() == control_image.size() &&
             osl_image.size() == 8u * 8u * 3u,
         "volume dispatch and control images have the same extent");

      double delta = 0.0;
      bool finite = true;
      for (size_t i = 0; i < osl_image.size(); ++i) {
        finite = finite && std::isfinite(osl_image[i]) &&
                 std::isfinite(control_image[i]);
        delta += std::fabs(double(osl_image[i]) - double(control_image[i]));
      }
      delta /= double(osl_image.size());
      ok(finite, "volume and control transport images are finite");
      ok(delta > 1e-3,
         "sampled OSL volume changes the shaded pixels (mean |delta| " +
             std::to_string(delta) + ")");
    }
  }

  // ── metadata-only program folds gettextureinfo at plan time ────────────
  {
    Scene scene;
    add_texture_info_osl_material(&scene, 400, "metadata");
    add_render_rig(&scene, 500);

    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "metadata OslShader builds a plan: " + err);
    ok(plan.osl_programs.size() == 1, "metadata program compiles");
    const PlanOslProgram& program = *plan.osl_programs[0];
    ok(program.textures.empty(),
       "metadata-only program has no texture bindings");
    ok((program.slot_mask & kOslSurfaceAlbedo) != 0,
       "metadata fixture declares the albedo slot");
    ok(program.msl_source.find("vres[0] = 4;") != std::string::npos &&
           program.msl_source.find("vres[1] = 4;") != std::string::npos,
       "plan folds the committed image's resolution");
    ok(program.msl_source.find("vchannels = 3;") != std::string::npos,
       "plan folds the committed image's source channels");
    ok(!program.link_entry.empty(),
       "metadata program exports the transport link wrapper");

    RenderOptions gpu_opts;
    gpu_opts.spp = 4;
    gpu_opts.resolution_over = "8x8";
    std::vector<float> osl_image;
    RenderStats osl_stats;
    std::string osl_error;
    const bool rendered =
        gpu_render(scene, gpu_opts, &osl_image, &osl_stats, &osl_error);
    if (!rendered && osl_error.find("no Metal device") != std::string::npos) {
      std::printf("osl_shader_plan_smoke: no Metal device; metadata dispatch "
                  "skipped\n");
    } else {
      ok(rendered, "metadata OSL material renders on Metal: " + osl_error);
      ok(osl_stats.backend == "metal", "metadata OSL transport uses Metal");

      Scene control = clone_scene(scene);
      control.links.clear();
      control.rebuild_index();
      EnginePlan control_plan;
      std::string control_error;
      ok(build(control, &control_plan, &control_error) &&
             control_plan.osl_programs.empty(),
         "metadata control scene has no OSL program: " + control_error);

      std::vector<float> control_image;
      RenderStats control_stats;
      std::string control_render_error;
      ok(gpu_render(control, gpu_opts, &control_image, &control_stats,
                    &control_render_error),
         "metadata control material renders on Metal: " +
             control_render_error);
      ok(osl_image.size() == control_image.size() &&
             osl_image.size() == 8u * 8u * 3u,
         "metadata dispatch and control images have the same extent");

      double delta = 0.0;
      bool finite = true;
      for (size_t i = 0; i < osl_image.size(); ++i) {
        finite = finite && std::isfinite(osl_image[i]) &&
                 std::isfinite(control_image[i]);
        delta += std::fabs(double(osl_image[i]) - double(control_image[i]));
      }
      delta /= double(osl_image.size());
      ok(finite, "metadata and control transport images are finite");
      ok(delta > 1e-3,
         "folded metadata changes the shaded pixels (mean |delta| " +
             std::to_string(delta) + ")");
    }
  }

  // ── default values come from the .oso ───────────────────────────────────
  {
    Scene scene;
    add_osl_material(&scene, 20, "defaults", false, 0.0, 0.25, false);
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "defaulted scene builds: " + err);
    ok(plan.osl_programs.size() == 1, "defaulted program compiles");
    ok(close(packed_float(plan.osl_programs[0]->param_block, 0), 1.0),
       "omitted gain falls back to the .oso default");
  }

  // ── inline source is accepted and content-dedupes ───────────────────────
  {
    Scene scene;
    add_osl_material(&scene, 30, "inline", true, 2.0);
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "inline .oso builds: " + err);
    ok(plan.osl_programs.size() == 1 && plan.osl_programs[0]->source_path.empty(),
       "inline source has no path and still compiles");
  }

  // ── dedupe: same program+params, different materials ────────────────────
  {
    Scene scene;
    add_osl_material(&scene, 40, "first", false, 2.0);
    add_osl_material(&scene, 50, "second", false, 2.0);
    // Give the second material a different authored albedo so the material
    // table stays at two entries while the program table dedupes.
    const Item* second = scene.get(51);
    ok(second != nullptr, "second material exists");
    const_cast<Item*>(second)->channel("albedo") = color(0.9, 0.8, 0.7);
    scene.rebuild_index();
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "two material scene builds: " + err);
    ok(plan.materials.size() == 2, "different materials keep two slots");
    ok(plan.osl_programs.size() == 1,
       "identical source+params share one program");
    ok(plan.materials[0].osl_program == plan.materials[1].osl_program,
       "both materials index the shared program");
    ok(plan.materials[0].osl == plan.materials[1].osl,
       "both materials share the program record");
  }

  // ── string filenames participate in plan dedupe ─────────────────────────
  {
    const std::string second_image = "build/osl_plan_string_2x2.ppm";
    {
      std::ofstream ppm(second_image, std::ios::binary);
      ok(static_cast<bool>(ppm), "create " + second_image);
      ppm << "P6\n2 2\n255\n";
      const unsigned char pixels[12] = {
          0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255};
      ppm.write(reinterpret_cast<const char*>(pixels), sizeof(pixels));
    }

    Scene scene;
    auto add_string_shader = [&](uint64_t base, const std::string& name,
                                 const std::string& filename, double albedo) {
      auto& shader = scene.add(base, "OslShader", name);
      shader.channel("role") = str("surface");
      shader.channel("source") =
          str("tests/osl/fixtures/string_param_texture.oso");
      shader.channel("param.filename") = str(filename);

      auto& material = scene.add(base + 1, "Material", name + " material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color(albedo, 0.2, 0.3);
      material.channel("roughness") = flt(0.9);

      auto& sphere = scene.add(base + 2, "Sphere", name + " sphere");
      sphere.channel("radius") = flt(1.0);
      sphere.channel("materialId") = integer(static_cast<long long>(base + 1));
      scene.links.push_back({{base, "output"}, {base + 1, "osl"}});
    };
    add_string_shader(90, "string first",
                      "tests/osl/fixtures/texture_grid.ppm", 0.1);
    add_string_shader(100, "string second", second_image, 0.4);
    add_string_shader(110, "string third",
                      "tests/osl/fixtures/texture_grid.ppm", 0.6);
    scene.rebuild_index();

    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err),
       "two string-filename materials build: " + err);
    ok(plan.osl_programs.size() == 2,
       "different string filenames are distinct plan programs (got " +
           std::to_string(plan.osl_programs.size()) + ")");
    bool saw_default = false;
    bool saw_second = false;
    for (const auto& program : plan.osl_programs) {
      ok(program->string_params.size() == 1 &&
             program->string_params[0].first == "filename",
         "string parameter value is part of the program record");
      if (!program->textures.empty() &&
          program->textures[0].path == "tests/osl/fixtures/texture_grid.ppm")
        saw_default = true;
      if (!program->textures.empty() &&
          program->textures[0].path == second_image)
        saw_second = true;
    }
    ok(saw_default && saw_second,
       "each program keeps its own resolved filename");
  }

  // ── different parameters produce a second program record ────────────────
  {
    Scene scene;
    add_osl_material(&scene, 60, "two", false, 2.0);
    add_osl_material(&scene, 70, "three", false, 3.0);
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "two parameter blocks build: " + err);
    ok(plan.osl_programs.size() == 2,
       "different parameter blocks are distinct plan programs");
    ok(plan.osl_programs[0]->source_hash == plan.osl_programs[1]->source_hash,
       "the content hash is the same");
    ok(plan.materials[0].osl_program != plan.materials[1].osl_program,
       "materials index different program records");
    ok(close(packed_float(plan.osl_programs[1]->param_block, 0), 3.0),
       "the second block carries the second gain");
  }

  // ── pattern role: reflect arbitrary outputs + link wrapper ──────────────
  {
    Scene scene;
    auto& shader = scene.add(140, "OslShader", "pattern outputs");
    shader.channel("role") = str("pattern");
    shader.channel("source") = str("tests/osl/fixtures/pattern_probe.oso");
    scene.rebuild_index();
    std::shared_ptr<const PlanOslProgram> program;
    std::string err;
    ok(build_osl_program(scene, *scene.get(140), "", &program, &err),
       "pattern program plans: " + err);
    ok(program->role == "pattern", "the plan reflects the pattern role");
    ok(program->pattern_outputs.size() == 4,
       "the plan reflects the four pattern outputs");
    if (program->pattern_outputs.size() == 4) {
      ok(program->pattern_outputs[0].name == "Fac" &&
             program->pattern_outputs[0].components == 1 &&
             !program->pattern_outputs[0].is_int,
         "the plan reflects the scalar float output");
      ok(program->pattern_outputs[1].field == "Color" &&
             program->pattern_outputs[1].type == "color" &&
             program->pattern_outputs[1].components == 3,
         "the plan reflects the color output");
      ok(program->pattern_outputs[3].type == "int" &&
             program->pattern_outputs[3].is_int,
         "the plan reflects the int output");
    }
    ok(program->link_entry.rfind("osl_link_", 0) == 0 &&
           program->link_entry.size() == std::string("osl_link_").size() +
                                             program->source_hash.size(),
       "the plan carries the pattern link wrapper for its content hash");
    ok(program->entry_name.rfind("osl_pattern_", 0) == 0,
       "the pattern entry is the typed per-program function");
    ok(program->result_struct.rfind("osl_result_", 0) == 0,
       "the pattern result is the per-program struct");
    ok(program->slot_mask == 0 && program->slots.empty(),
       "pattern programs claim no Stage A slots");
    ok(program->closure_packet_bytes == 0 && program->closure_output.empty(),
       "pattern programs carry no closure packet");
    ok(program->params.size() == 2 && program->param_block_bytes > 0,
       "pattern parameters pack into the constant block");
  }

  // ── closure role from OSL source (F5) ──────────────────────────────────
  {
    Scene scene;
    auto& shader = scene.add(150, "OslShader", "closure source");
    shader.channel("role") = str("closure");
    shader.channel("source") = str("tests/osl/fixtures/closure_param.osl");
    auto& material = scene.add(151, "Material", "closure source material");
    material.channel("model") = str("Diffuse");
    auto& sphere = scene.add(152, "Sphere", "closure source sphere");
    sphere.channel("radius") = flt(1.0);
    sphere.channel("materialId") = integer(151);
    scene.links.push_back({{150, "output"}, {151, "osl"}});
    scene.rebuild_index();
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err),
       "closure source program plans: " + err);
    ok(plan.osl_programs.size() == 1, "one closure source program");
    if (!plan.osl_programs.empty()) {
      const PlanOslProgram& program = *plan.osl_programs[0];
      ok(program.role == "closure", "the plan reflects the closure role");
      ok(program.source_kind == "osl",
         "closure source keeps its source-kind provenance");
      ok(program.frontend_version == "0.18.0-f5",
         "closure source records the F5 front-end version");
      ok(program.closure_output == "Ci",
         "closure source names the global Ci output");
      ok(program.closure_packet_bytes == 400,
         "closure source carries one 400-byte packet");
      ok(program.entry_name.rfind("osl_closure_", 0) == 0,
         "closure source entry is the closure packet entry");
      ok(program.params.size() == 1 && program.param_block_bytes == 400,
         "closure source transports one 400-byte closure parameter");
    }
  }
  {
    // An authored closure role on a pattern interface is a located front-end
    // error, not a silent dispatch with the wrong result ABI.
    Scene scene;
    auto& shader = scene.add(160, "OslShader", "closure mismatch");
    shader.channel("role") = str("closure");
    shader.channel("source") = str("tests/osl/fixtures/pattern_probe.osl");
    auto& material = scene.add(161, "Material", "closure mismatch material");
    material.channel("model") = str("Diffuse");
    auto& sphere = scene.add(162, "Sphere", "closure mismatch sphere");
    sphere.channel("radius") = flt(1.0);
    sphere.channel("materialId") = integer(161);
    scene.links.push_back({{160, "output"}, {161, "osl"}});
    scene.rebuild_index();
    build_error(&scene, "role");
  }

  // ── fixed path is untouched ─────────────────────────────────────────────
  {
    Scene scene;
    auto& material = scene.add(80, "Material", "plain");
    material.channel("model") = str("Diffuse");
    auto& sphere = scene.add(81, "Sphere", "plain sphere");
    sphere.channel("radius") = flt(1.0);
    sphere.channel("materialId") = integer(80);
    scene.rebuild_index();
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "fixed-path scene builds: " + err);
    ok(plan.materials.size() == 1, "fixed material resolves");
    ok(plan.materials[0].osl_program == -1, "no OSL program on the fixed path");
    ok(!plan.materials[0].osl, "no OSL record on the fixed path");
    ok(plan.osl_programs.empty(), "no OSL program table on the fixed path");
  }

  // ── named errors ────────────────────────────────────────────────────────
  {
    // A pattern program is not a shading description. Until shader groups can
    // connect its outputs, linking it as a Material's `osl` program is a
    // named plan error (never a surface dispatch with the wrong result ABI).
    Scene scene;
    SceneParts parts =
        add_osl_material(&scene, 145, "pattern material", false, 2.0);
    Item* shader = const_cast<Item*>(scene.get(parts.shader));
    shader->channel("role") = str("pattern");
    shader->channel("source") = str("tests/osl/fixtures/pattern_probe.oso");
    scene.rebuild_index();
    build_error(&scene, "not a shading description");
  }
  {
    Scene scene;
    SceneParts parts = add_osl_material(&scene, 90, "volume", false, 2.0);
    scene.get(parts.shader)->channel("role") = str("volume");
    scene.rebuild_index();
    build_error(&scene, "not implemented");
  }
  {
    // B2b5: sheen is now transportable, so the full packet fixture plan-binds.
    // Its lobe mixture is refused per hit by the transport (covered by
    // osl_closure_smoke), not by the plan type/flag set.
    Scene scene;
    SceneParts parts = add_osl_material(&scene, 95, "closure", false, 2.0);
    Item* shader = const_cast<Item*>(scene.get(parts.shader));
    shader->channel("role") = str("closure");
    shader->channel("source") = str("tests/osl/fixtures/closure_packet_a.oso");
    scene.rebuild_index();
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err), "full packet fixture plan binds: " + err);
  }
  {
    // Oren-Nayar is a diffuse type with an unsupported sampling flag, so the
    // plan still refuses it by name.
    Scene scene;
    auto& shader = scene.add(100, "OslShader", "oren-nayar closure");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") =
        str("OpenShadingLanguage 1.00\nshader con\n"
            "oparam closure color Ci 0\nglobal normal N\n"
            "const string $cd \"oren_nayar_diffuse_bsdf\"\n"
            "const color $a 0.5 0.5 0.5\nconst float $r 0.4\n"
            "temp closure color $d\ncode ___main___\n"
            "\tclosure $d $cd N $a $r\n\tassign Ci $d\n\tend\n");
    auto& material = scene.add(101, "Material", "oren-nayar material");
    material.channel("model") = str("Diffuse");
    auto& sphere = scene.add(102, "Sphere", "oren-nayar sphere");
    sphere.channel("radius") = flt(1.0);
    sphere.channel("materialId") = integer(101);
    scene.links.push_back({{100, "output"}, {101, "osl"}});
    scene.rebuild_index();
    build_error(&scene, "cannot integrate closure flag(s)");
  }
  {
    // B2b4: a delta transmission is `refraction`, the Fresnel transmission
    // half of the dielectric interface. The plan accepts it (B2b3 refused it
    // until Snell/TIR landed).
    Scene scene;
    auto& shader = scene.add(96, "OslShader", "refraction closure");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") =
        str("OpenShadingLanguage 1.00\nshader cr\noparam closure color Ci 0\n"
            "global normal N\nconst string $cr \"refraction\"\n"
            "const float $e 1.5\ntemp closure color $r\n"
            "code ___main___\n\tclosure $r $cr N $e\n\tassign Ci $r\n\tend\n");
    auto& material = scene.add(97, "Material", "refraction material");
    material.channel("model") = str("Diffuse");
    auto& sphere = scene.add(98, "Sphere", "refraction sphere");
    sphere.channel("radius") = flt(1.0);
    sphere.channel("materialId") = integer(97);
    scene.links.push_back({{96, "output"}, {97, "osl"}});
    scene.rebuild_index();
    EnginePlan plan;
    std::string err;
    ok(build(scene, &plan, &err),
       "the plan binds a refraction closure: " + err);
  }
  {
    Scene scene;
    SceneParts parts = add_osl_material(&scene, 100, "missing", false, 2.0);
    Item* shader = const_cast<Item*>(scene.get(parts.shader));
    shader->channels.erase(
        std::remove_if(shader->channels.begin(), shader->channels.end(),
                       [](const std::pair<std::string, Channel>& entry) {
                         return entry.first == "source";
                       }),
        shader->channels.end());
    scene.rebuild_index();
    build_error(&scene, "missing source");
  }
  {
    Scene scene;
    SceneParts parts = add_osl_material(&scene, 110, "both", false, 2.0);
    scene.get(parts.shader)->channel("sourceInline") = str("OpenShadingLanguage 1.00\n");
    scene.rebuild_index();
    build_error(&scene, "mutually exclusive");
  }
  {
    Scene scene;
    SceneParts parts = add_osl_material(&scene, 120, "badlink", false, 2.0);
    // Point the material's `osl` link at the sphere instead of the shader.
    for (Link& link : scene.links) {
      if (link.to.id == parts.material && link.to.ch == "osl")
        link.from.id = parts.sphere;
    }
    scene.rebuild_index();
    build_error(&scene, "must be an OslShader");
  }
  {
    Scene scene;
    SceneParts parts = add_osl_material(&scene, 130, "badchannel", false, 2.0);
    for (Link& link : scene.links) {
      if (link.to.id == parts.material && link.to.ch == "osl")
        link.from.ch = "program";
    }
    scene.rebuild_index();
    build_error(&scene, "'output' channel");
  }

  // ── F6: `.osl` source through the in-repo front end (design/65 F6) ──────
  // The front end lowers OSL source to the same `ir::Module` the `.oso`
  // reader builds, so everything below (emitter, reflection, packing,
  // transport) is the established pipeline. The checks assert the routing,
  // provenance, cache identity, and that plan errors carry file:line:column.
  {
    Scene scene;
    SceneParts parts{60, 61, 62};
    auto& shader = scene.add(parts.shader, "OslShader", "frontend_stage_a");
    shader.channel("role") = str("surface");
    shader.channel("source") =
        str("tests/osl/fixtures/frontend_stage_a.osl");
    shader.channel("param.gain") = flt(2.0);
    shader.channel("param.tint") = color(0.25, 0.5, 0.75);
    shader.channel("param.rough") = flt(0.7);
    shader.channel("param.lens.k") = flt(3.0);
    auto& material =
        scene.add(parts.material, "Material", "frontend material");
    material.channel("model") = str("Specular");
    auto& sphere = scene.add(parts.sphere, "Sphere", "frontend sphere");
    sphere.channel("radius") = flt(1.0);
    sphere.channel("materialId") =
        integer(static_cast<long long>(parts.material));
    scene.links.push_back({{parts.shader, "output"}, {parts.material, "osl"}});
    scene.rebuild_index();

    std::shared_ptr<const PlanOslProgram> program;
    std::string err;
    ok(build_osl_program(scene, *scene.get(parts.shader), "", &program, &err),
       "an .osl-sourced OslShader builds a plan: " + err);
    ok(program && program->source_kind == "osl",
       "the plan records the source kind");
    ok(program && !program->frontend_version.empty(),
       "the plan records the front-end version");
    ok(program &&
           program->manifest_json.find("\"source_kind\": \"osl\"") !=
               std::string::npos &&
           program->manifest_json.find("\"frontend_version\":") !=
               std::string::npos,
       "the manifest records the provenance");
    ok(program && program->source_hash == program->token &&
           program->source_hash.size() == 16,
       "the .osl cache token is the record identity");
    ok(program && program->slots.size() == 6 &&
           program->slot_mask == kOslSurfaceAllSlots,
       "the .osl surface reflects the closed slot ABI");
    ok(program && program->params.size() == 5 &&
           program->params[1].name == "tint" &&
           program->params[1].offset == 16 && program->params[1].bytes == 16 &&
           program->params[3].name == "lens.k" &&
           program->params[3].offset == 36 && program->params[3].bytes == 4 &&
           program->params[4].name == "lens.tint" &&
           program->params[4].offset == 48 && program->params[4].bytes == 16,
       "the .osl parameter layout matches the .oso fixture's, and the struct "
       "field follows the plain params while the container is skipped");
    ok(program && close(packed_float(program->param_block, 0), 2.0) &&
           close(packed_float(program->param_block, 16), 0.25) &&
           close(packed_float(program->param_block, 20), 0.5) &&
           close(packed_float(program->param_block, 24), 0.75) &&
           close(packed_float(program->param_block, 32), 0.7) &&
           close(packed_float(program->param_block, 36), 3.0) &&
           close(packed_float(program->param_block, 48), 0.9) &&
           close(packed_float(program->param_block, 52), 0.8) &&
           close(packed_float(program->param_block, 56), 0.7),
       "the .osl parameters pack like the .oso pipeline packs them, and the "
       "authored struct field packs at its dotted channel");

    // The compiled plan carries the same record, and the material renders
    // through the unchanged Stage A transport.
    EnginePlan plan;
    ok(build(scene, &plan, &err), "the .osl material builds a plan: " + err);
    ok(plan.osl_programs.size() == 1 &&
           plan.osl_programs[0]->source_kind == "osl",
       "the built plan carries the .osl program");
    add_render_rig(&scene, 300);
    EnginePlan render_plan;
    ok(build(scene, &render_plan, &err),
       "the .osl scene rebuilds with the render rig: " + err);
    RenderOptions gpu_opts;
    gpu_opts.spp = 4;
    gpu_opts.resolution_over = "8x8";
    std::vector<float> osl_image;
    RenderStats osl_stats;
    std::string osl_error;
    const bool rendered =
        gpu_render(scene, gpu_opts, &osl_image, &osl_stats, &osl_error);
    if (!rendered && osl_error.find("no Metal device") != std::string::npos) {
      std::printf(
          "osl_shader_plan_smoke: no Metal device; .osl dispatch skipped\n");
    } else {
      ok(rendered, "the .osl material renders on Metal: " + osl_error);
      ok(osl_stats.backend == "metal", "the .osl transport uses Metal");
    }

    // Two items naming the same .osl share one cache token.
    Scene twin;
    SceneParts twin_parts{70, 71, 72};
    auto& twin_shader =
        twin.add(twin_parts.shader, "OslShader", "frontend_stage_a_twin");
    twin_shader.channel("role") = str("surface");
    twin_shader.channel("source") =
        str("tests/osl/fixtures/frontend_stage_a.osl");
    twin.rebuild_index();
    std::shared_ptr<const PlanOslProgram> twin_program;
    ok(build_osl_program(twin, *twin.get(twin_parts.shader), "", &twin_program,
                         &err) &&
           twin_program->source_hash == program->source_hash,
       "the same .osl source shares one cache token");

    // The include-hash part of the F6 cache key: an edited header
    // invalidates the token even when the shader source is byte-identical.
    // The fixture pair is written under build/ so nothing committed changes.
    const std::string inc_header = "build/osl_f6_inc.h";
    const std::string inc_source = "build/osl_f6_include.osl";
    auto write_text = [](const std::string& file, const std::string& body) {
      std::ofstream out(file, std::ios::binary);
      out << body;
    };
    auto compile_include = [&](std::string* hash_out, std::string* error_out) {
      Scene include_scene;
      auto& include_shader =
          include_scene.add(80, "OslShader", "frontend_include");
      include_shader.channel("role") = str("pattern");
      include_shader.channel("source") = str(inc_source);
      include_scene.rebuild_index();
      std::shared_ptr<const PlanOslProgram> include_program;
      if (!build_osl_program(include_scene, *include_scene.get(80), "",
                             &include_program, error_out) ||
          !include_program)
        return false;
      *hash_out = include_program->source_hash;
      return true;
    };
    write_text(inc_header, "#define F6_GAIN 2.0\n");
    write_text(inc_source,
               "#include \"osl_f6_inc.h\"\n"
               "shader inc_pattern(output float Fac = 0)\n"
               "{ Fac = F6_GAIN * u; }\n");
    std::string hash_a;
    ok(compile_include(&hash_a, &err), "an .osl with an include compiles: " + err);
    write_text(inc_header, "#define F6_GAIN 3.0\n");
    std::string hash_b;
    ok(compile_include(&hash_b, &err), "the edited include still compiles");
    ok(!hash_a.empty() && !hash_b.empty() && hash_a != hash_b,
       "editing an include invalidates the cache token");
    write_text(inc_header, "#define F6_GAIN 2.0\n");
    std::string hash_again;
    ok(compile_include(&hash_again, &err), "the restored include compiles");
    ok(hash_again == hash_a,
       "restoring the include restores the cache token");

    // Inline OSL source routes through the front end too.
    Scene inline_scene;
    auto& inline_shader =
        inline_scene.add(90, "OslShader", "inline_frontend");
    inline_shader.channel("role") = str("pattern");
    inline_shader.channel("sourceInline") = str(
        "shader inline_frontend(\n"
        "    output float Fac = 0,\n"
        "    output color Col = color(0.0, 0.0, 0.0))\n"
        "{ Fac = u; Col = color(u, v, 0.0); }\n");
    inline_scene.rebuild_index();
    std::shared_ptr<const PlanOslProgram> inline_program;
    ok(build_osl_program(inline_scene, *inline_scene.get(90), "",
                         &inline_program, &err),
       "inline OSL source lowers: " + err);
    ok(inline_program && inline_program->source_kind == "osl" &&
           inline_program->pattern_outputs.size() == 2,
       "the inline program reflects its outputs");

    // The F3a library target compiles through the same plan path.
    Scene mandel;
    auto& mandel_shader = mandel.add(100, "OslShader", "mandelbrot");
    mandel_shader.channel("role") = str("pattern");
    mandel_shader.channel("source") =
        str("library/osl/SAMandelbrot/SAMandelbrot.osl");
    mandel.rebuild_index();
    std::shared_ptr<const PlanOslProgram> mandel_program;
    ok(build_osl_program(mandel, *mandel.get(100), "", &mandel_program, &err),
       "SAMandelbrot.osl lowers through the plan: " + err);
    ok(mandel_program && mandel_program->pattern_outputs.size() == 1 &&
           mandel_program->pattern_outputs[0].name == "Fac",
       "the Mandelbrot pattern output is reflected");

    // The committed `.oso` routing is untouched and records its own kind.
    Scene oso;
    auto& oso_shader = oso.add(110, "OslShader", "oso_regression");
    oso_shader.channel("role") = str("surface");
    oso_shader.channel("source") = str(kFixture);
    oso.rebuild_index();
    std::shared_ptr<const PlanOslProgram> oso_program;
    ok(build_osl_program(oso, *oso.get(110), "", &oso_program, &err),
       "the .oso routing still compiles: " + err);
    ok(oso_program && oso_program->source_kind == "oso" &&
           oso_program->frontend_version.empty(),
       "the .oso record has no front-end provenance");

    // A source with an unknown extension is a named routing error.
    Scene unknown;
    auto& unknown_shader =
        unknown.add(120, "OslShader", "unknown_extension");
    unknown_shader.channel("role") = str("surface");
    unknown_shader.channel("source") = str("tests/osl/fixtures/README.md");
    unknown.rebuild_index();
    std::shared_ptr<const PlanOslProgram> unknown_program;
    std::string unknown_error;
    ok(!build_osl_program(unknown, *unknown.get(120), "", &unknown_program,
                          &unknown_error),
       "an unknown source extension is refused");
    ok(unknown_error.find("no .oso/.osl extension") != std::string::npos,
       "the routing refusal names the supported kinds: " + unknown_error);

    // Front-end refusals surface file:line:column in the plan error.
    Scene refusal;
    auto& refusal_shader = refusal.add(130, "OslShader", "frontend_refusal");
    refusal_shader.channel("role") = str("surface");
    refusal_shader.channel("source") =
        str("tests/osl/fixtures/frontend_refusal.osl");
    refusal.rebuild_index();
    std::shared_ptr<const PlanOslProgram> refusal_program;
    std::string refusal_error;
    ok(!build_osl_program(refusal, *refusal.get(130), "", &refusal_program,
                          &refusal_error),
       "an unsupported .osl construct fails the plan");
    ok(refusal_error.find("tests/osl/fixtures/frontend_refusal.osl:9:") !=
               std::string::npos &&
           refusal_error.find("lower/closure-array-not-in-f5") !=
               std::string::npos,
       "the plan error names file:line:column and the code: " +
           refusal_error);
  }

  std::printf("osl_shader_plan_smoke: PASS (%d checks)\n", checks);
  return 0;
}
