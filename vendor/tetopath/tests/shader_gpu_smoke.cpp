// tetopath — generated-program runtime gate (source generation → compile).
//
// Contract: docs/design/29 §2.4 + include/tetopath/shader_gpu.h. The node
// graph is lowered to straight-line MSL by emit_shader_program_msl(),
// compiled in-process with newLibraryWithSource:, and dispatched on the live
// device; the result must match the CPU oracle (eval_shader_surface) over a
// hit-point corpus. This is the "only then compiles" half of the pipeline;
// the transport-linked dispatch (Material.shader) is the M2 slice.
//
// Skips loudly on a machine with no Metal device (same policy as
// tests/osl_bench.sh).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/gpu.h"
#include "tetopath/shader_gpu.h"
#include "tetopath/shader_msl_emitter.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

// oracle per-channel for pure-arithmetic graphs — bit-stable; transcendental-
// carrying channels may differ in the last floats, so compare with a small
// relative tolerance and note exact-vs-tolerance behavior.
double rel(double a, double b) {
  return std::fabs(a - b) / std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

bool field_ok(double a, double b, double tol) {
  if (std::isfinite(a) != std::isfinite(b)) return false;
  if (!std::isfinite(a)) return true;  // both Inf/NaN of the same class
  return rel(a, b) <= tol;
}

void compare(const std::vector<ShaderSurfaceValues>& gpu,
             const std::vector<ShaderSurfaceValues>& cpu, double tol,
             const char* what) {
  ok(gpu.size() == cpu.size(), what);
  for (size_t i = 0; i < gpu.size(); ++i) {
    const ShaderSurfaceValues& g = gpu[i];
    const ShaderSurfaceValues& c = cpu[i];
    auto vec = [&](const Vec3& a, const Vec3& b) {
      return field_ok(a.x, b.x, tol) && field_ok(a.y, b.y, tol) &&
             field_ok(a.z, b.z, tol);
    };
    ok(vec(g.base_color, c.base_color), "base_color parity (node graph)");
    ok(field_ok(g.base_weight, c.base_weight, tol), "base_weight parity");
    ok(field_ok(g.metalness, c.metalness, tol), "metalness parity");
    ok(field_ok(g.roughness, c.roughness, tol), "roughness parity");
    ok(field_ok(g.specular_ior, c.specular_ior, tol), "specular_ior parity");
    ok(field_ok(g.specular_weight, c.specular_weight, tol),
       "specular_weight parity");
    ok(vec(g.specular_color, c.specular_color), "specular_color parity");
    ok(field_ok(g.transmission, c.transmission, tol), "transmission parity");
    ok(vec(g.transmission_color, c.transmission_color),
       "transmission_color parity");
    ok(field_ok(g.transmission_depth, c.transmission_depth, tol),
       "transmission_depth parity");
    ok(vec(g.emission_color, c.emission_color), "emission_color parity");
    ok(field_ok(g.emission_weight, c.emission_weight, tol),
       "emission_weight parity");
    ok(vec(g.normal, c.normal), "normal parity");
    ok(field_ok(g.coat, c.coat, tol), "coat parity");
    ok(field_ok(g.coat_roughness, c.coat_roughness, tol),
       "coat_roughness parity");
    ok(field_ok(g.coat_ior, c.coat_ior, tol), "coat_ior parity");
    ok(field_ok(g.sheen, c.sheen, tol), "sheen parity");
    ok(vec(g.sheen_color, c.sheen_color), "sheen_color parity");
    ok(field_ok(g.sheen_roughness, c.sheen_roughness, tol),
       "sheen_roughness parity");
    ok(field_ok(g.opacity, c.opacity, tol), "opacity parity");
  }
}

// Varied hit-point corpus: plane positions on a grid plus time drift.
std::vector<GpuShaderSample> make_samples(int n) {
  std::vector<GpuShaderSample> out;
  out.resize(size_t(n));
  const int side = int(std::sqrt(double(n)));
  for (int i = 0; i < n; ++i) {
    GpuShaderSample& s = out[size_t(i)];
    const float x = float(i % side) / float(side);
    const float y = float(i / side) / side;
    s.object_p[0] = x * 2.0f - 1.0f;
    s.object_p[1] = 0.0f;
    s.object_p[2] = y * 2.0f - 1.0f;
    s.uv[0] = x;
    s.uv[1] = y;
    s.normal[0] = 0.0f;
    s.normal[1] = 1.0f;
    s.normal[2] = 0.0f;
    s.tangent[0] = 1.0f;
    s.tangent[1] = 0.0f;
    s.tangent[2] = 0.0f;
    s.bitangent[0] = 0.0f;
    s.bitangent[1] = 0.0f;
    s.bitangent[2] = 1.0f;
    s.geom_color[0] = 0.5f + x * 0.5f;
    s.geom_color[1] = 0.25f + y * 0.25f;
    s.geom_color[2] = 0.1f;
    s.time = float(i) * 0.01f;
    s.frame = float(i % 12);
  }
  return out;
}

std::vector<ShaderEvalContext> oracle_contexts(const std::vector<GpuShaderSample>& s) {
  std::vector<ShaderEvalContext> out;
  out.resize(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    out[i].object_p = {s[i].object_p[0], s[i].object_p[1], s[i].object_p[2]};
    out[i].uv = {s[i].uv[0], s[i].uv[1]};
    out[i].normal = {s[i].normal[0], s[i].normal[1], s[i].normal[2]};
    out[i].tangent = {s[i].tangent[0], s[i].tangent[1], s[i].tangent[2]};
    out[i].bitangent = {s[i].bitangent[0], s[i].bitangent[1],
                        s[i].bitangent[2]};
    out[i].geom_color = {s[i].geom_color[0], s[i].geom_color[1],
                         s[i].geom_color[2]};
    out[i].time = s[i].time;
    out[i].frame = s[i].frame;
  }
  return out;
}

const char* kGraph = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="mix" />
    <input name="metalness" type="float" nodename="smooth" />
    <input name="specular_roughness" type="float" nodename="noise3d" />
  </standard_surface>
  <mix name="mix" type="color3">
    <input name="bg" type="color3" value="0.9, 0.4, 0.2" />
    <input name="fg" type="color3" value="0.1, 0.6, 0.8" />
    <input name="mix" type="float" nodename="fract" />
  </mix>
  <fract name="fract" type="float">
    <input name="in" type="float" nodename="position_x" />
  </fract>
  <position name="position_x" type="vector3">
    <input name="space" type="string" value="object" />
  </position>
  <smoothstep name="smooth" type="float">
    <input name="in" type="float" value="0.35" />
    <input name="low" type="float" value="0.2" />
    <input name="high" type="float" value="0.8" />
  </smoothstep>
  <noise3d name="noise3d" type="float">
    <input name="position" type="vector3" value="0.7, 1.3, 2.1" />
    <input name="octaves" type="integer" value="4" />
  </noise3d>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

const char* kImageGraph = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="img" />
  </standard_surface>
  <image name="img" type="color3">
    <input name="file" type="filename" value="tex.png" />
  </image>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

GpuShaderEvalTiming compile_timing;

void run_program(const std::string& xml, double tol, const char* what,
                 int corpus_size = 64) {
  ShaderProgram program;
  std::string compile_err;
  ok(compile_materialx_shader_text(xml, "doc/" + std::string(what) + ".mtlx",
                                   "", &program, &compile_err),
     (std::string("compile ") + what).c_str());

  const std::vector<GpuShaderSample> samples = make_samples(corpus_size);
  const std::vector<ShaderEvalContext> ctxs = oracle_contexts(samples);

  std::vector<ShaderSurfaceValues> cpu;
  cpu.assign(samples.size(), ShaderSurfaceValues{});
  for (size_t i = 0; i < cpu.size(); ++i)
    eval_shader_surface(program, ctxs[i], &cpu[i]);

  std::vector<ShaderSurfaceValues> gpu;
  gpu.assign(samples.size(), ShaderSurfaceValues{});
  std::string err;
  GpuShaderEvalTiming timing;
  const bool dispatched =
      gpu_shader_program_eval(program, samples.data(), int(samples.size()),
                              nullptr, gpu.data(), &timing, &err);
  if (!err.empty()) std::printf("(error: %s)\n", err.c_str());
  ok(dispatched, "GPU dispatch");
  compare(gpu, cpu, tol, what);

  // Cache: the second call must not recompile the library (same content
  // hash), and the names keep the content-addressed convention.
  std::string second_err;
  ok(gpu_shader_program_eval(program, samples.data(), 2, nullptr,
                             gpu.data(), &timing, &second_err),
     "cached dispatch");
  ok(second_err.empty() && timing.library_cached,
     "second call reports a cached library");
  GpuShaderEvalTiming named;
  std::string named_err;
  ok(gpu_shader_program_eval(program, samples.data(), 2, nullptr, gpu.data(),
                             &named, &named_err),
     "timing dispatch");
  ok(named.entry_name.rfind("tp_surface_", 0) == 0 &&
         named.entry_name.size() == std::strlen("tp_surface_") + 16,
     "entry name is tp_surface_<hash>");
  ok(named.probe_kernel.rfind("tp_probe_", 0) == 0, "probe kernel name");
}

}  // namespace

int main() {
  if (!gpu_info().available) {
    std::printf("SKIP: no Metal device\n");
    return 0;
  }
  run_program(kGraph, 2e-5, "graph_mixed");
  run_program(
      R"XML(<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader" />
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML",
      0.0, "flat_defaults");

  // Refusal: image graphs do not dispatch yet, and the refusal names the
  // image count instead of silently flattening to a neutral result.
  ShaderProgram image_program;
  std::string image_err;
  ok(compile_materialx_shader_text(kImageGraph, "doc/image.mtlx", "",
                                   &image_program, &image_err),
     "compile image graph");
  std::vector<ShaderSurfaceValues> gpu(1);
  std::string dispatch_err;
  const std::vector<GpuShaderSample> one = make_samples(1);
  ok(!gpu_shader_program_eval(image_program, one.data(), 1, nullptr, gpu.data(),
                              &compile_timing, &dispatch_err),
     "image program refuses to dispatch");
  ok(dispatch_err.find("1 image") != std::string::npos &&
         dispatch_err.find("texture binding") != std::string::npos,
     "refusal names texture binding");

  std::printf("shader_gpu_smoke: %d checks ok\n", checks);
  return 0;
}
