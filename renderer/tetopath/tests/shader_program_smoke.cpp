// tetopath — native MaterialX shader program gate.
//
// Contract: docs/design/50-materialx-native-rework.md. The CPU oracle is the
// behavioral source of truth; the GPU side evaluates the same closed op set
// via source generation (`shader_msl_emitter.cpp` -> in-process compile +
// dispatch, gated by `shader_gpu_smoke`). This test pins the
// compiler/evaluator behavior that the GPU path must mirror.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/image.h"
#include "tetopath/shader_program.h"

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

void near(double actual, double expected, double eps, const char* what) {
  ++checks;
  if (!(std::fabs(actual - expected) <= eps)) {
    std::printf("FAIL %d: %s (got %.6f expected %.6f)\n", checks, what,
                actual, expected);
    std::exit(1);
  }
}

const char* kStandardSurface = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" value="0.2, 0.4, 0.6" />
    <input name="base" type="float" value="0.5" />
    <input name="metalness" type="float" value="0.25" />
    <input name="specular_roughness" type="float" value="0.3" />
    <input name="specular_IOR" type="float" value="1.7" />
    <input name="specular" type="float" value="1.0" />
    <input name="emission" type="float" value="2.0" />
    <input name="emission_color" type="color3" value="0.1, 0.2, 0.3" />
  </standard_surface>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

const char* kGraph = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="mix" />
    <input name="specular_roughness" type="float" nodename="scale" />
  </standard_surface>
  <multiply name="scale" type="float">
    <input name="in1" type="float" value="0.5" />
    <input name="in2" type="float" value="0.4" />
  </multiply>
  <mix name="mix" type="color3">
    <input name="bg" type="color3" value="1, 0, 0" />
    <input name="fg" type="color3" value="0, 0, 1" />
    <input name="mix" type="float" value="0.25" />
  </mix>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

const char* kImage = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="tex" />
  </standard_surface>
  <image name="tex" type="color3">
    <input name="file" type="filename" value="dummy.tga" />
    <input name="color_space" type="string" value="linear" />
    <input name="uaddressmode" type="string" value="clamp" />
    <input name="vaddressmode" type="string" value="clamp" />
  </image>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

const char* kPlace2d = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="tex" />
  </standard_surface>
  <image name="tex" type="color3">
    <input name="file" type="filename" value="dummy.tga" />
    <input name="color_space" type="string" value="linear" />
    <input name="texcoord" type="vector2" nodename="place" />
  </image>
  <place2d name="place" type="vector2">
    <input name="texcoord" type="vector2" nodename="uv" />
    <input name="scale" type="vector2" value="2, 2" />
    <input name="offset" type="vector2" value="0.25, 0.5" />
  </place2d>
  <texcoord name="uv" type="vector2">
    <input name="index" type="integer" value="0" />
  </texcoord>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

const char* kUnsupported = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="L" />
  </standard_surface>
  <layer name="L" type="color3">
    <input name="fg" type="color3" value="1, 1, 1" />
  </layer>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

PlanImage red_image() {
  PlanImage image;
  image.width = 1;
  image.height = 1;
  image.rgba = {0.9f, 0.1f, 0.05f, 1.0f};
  return image;
}

}  // namespace

int main() {
  std::string err;
  ShaderProgram program;

  ok(compile_materialx_shader_text(kStandardSurface, "test.mtlx", "M",
                                   &program, &err),
     "standard_surface compiles");
  ok(program.family == kShaderFamilyStandardSurface, "family resolved");
  ok(program.material_name == "M", "material name recorded");
  ok(program.shader_name == "SR", "shader name recorded");
  ok(program.base_color.present(), "base_color channel present");

  ShaderEvalContext ctx;
  ShaderSurfaceValues values;
  eval_shader_surface(program, ctx, &values);
  near(values.base_color.x, 0.1, 1e-6, "base_color.r * base");
  near(values.base_color.y, 0.2, 1e-6, "base_color.g * base");
  near(values.base_color.z, 0.3, 1e-6, "base_color.b * base");
  near(values.metalness, 0.25, 1e-6, "metalness");
  near(values.roughness, 0.3, 1e-6, "roughness");
  near(values.specular_ior, 1.7, 1e-6, "ior");
  near(values.emission_weight, 2.0, 1e-6, "emission weight");
  near(values.emission_color.y, 0.2, 1e-6, "emission color");

  // Math graph: mix(bg=red, fg=blue, 0.25) and multiply(0.5, 0.4).
  ok(compile_materialx_shader_text(kGraph, "graph.mtlx", "", &program, &err),
     "math graph compiles");
  eval_shader_surface(program, ctx, &values);
  near(values.base_color.x, 0.75, 1e-6, "mix red channel");
  near(values.base_color.z, 0.25, 1e-6, "mix blue channel");
  near(values.roughness, 0.2, 1e-6, "multiply result");

  // Image sampling: the program owns one image ref; the plan table is passed
  // separately and indexed through image_slots.
  ok(compile_materialx_shader_text(kImage, "image.mtlx", "", &program, &err),
     "image graph compiles");
  ok(program.images.size() == 1, "one image ref");
  ok(program.images[0].color_space == 0, "linear color space");
  ok(program.images[0].wrap == 1, "clamp wrap");
  std::vector<PlanImage> images;
  images.push_back(red_image());
  std::vector<int> slots{0};
  ctx.uv = {0.5, 0.5};
  ctx.images = &images;
  ctx.image_slots = &slots;
  eval_shader_surface(program, ctx, &values);
  near(values.base_color.x, 0.9, 1e-5, "image red");
  near(values.base_color.y, 0.1, 1e-5, "image green");
  near(values.base_color.z, 0.05, 1e-5, "image blue");

  // place2d: uv 0.5 -> (0.5 - 0) / 2 - 0.25 = 0.0; v -> 0.5/2 - 0.5 = -0.25,
  // clamped to texel 0 for a 1x1 image.
  ok(compile_materialx_shader_text(kPlace2d, "place.mtlx", "", &program, &err),
     "place2d graph compiles");
  eval_shader_surface(program, ctx, &values);
  near(values.base_color.x, 0.9, 1e-5, "place2d samples");

  // Unsupported node: compile succeeds with a diagnostic and a neutral value.
  ok(compile_materialx_shader_text(kUnsupported, "unsupported.mtlx", "",
                                   &program, &err),
     "unsupported graph still compiles");
  ok(!program.diagnostics.empty(), "unsupported node diagnosed");
  eval_shader_surface(program, ctx, &values);
  near(values.base_color.x, 0.0, 1e-6, "neutral constant used");
  // Missing material is a loud compile error.
  ok(!compile_materialx_shader_text(kStandardSurface, "test.mtlx", "Missing",
                                    &program, &err),
     "missing material rejected");
  ok(!err.empty(), "missing material diagnostic");

  std::printf("shader_program_smoke: %d checks\n", checks);
  return 0;
}
