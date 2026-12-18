// tetopath CLI — headless renderer + scene tool verbs.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/demo.h"
#include "tetopath/device_config.h"
#include "tetopath/gpu.h"
#include "tetopath/library.h"
#include "tetopath/live_server.h"
#include "tetopath/lighting.h"
#include "tetopath/materialx.h"
#include "tetopath/outstage.h"
#include "tetopath/plan.h"
#include "tetopath/osl_source_graph.h"
#include "tetopath/osl_stdlib_table.h"
#include "tetopath/osl_conformance.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "tetopath/supervisor.h"

static void usage() {
  std::cout << "tetopath — clean-room standalone renderer (Phase 5e)\n"
               "  render <scene.mrx> [-o out.tga|out.exr] [--spp N] [--res WxH]\n"
               "         [--film-scale 1|2|4] [--depth N] [--exposure X]\n"
               "         [--display Linear|sRGB|ACES|sRGB709|Filmic|AgX]\n"
               "         [--frame-index N]  select Volume.frame for this render (TV0)\n"
               "         [--dither] [--adaptive] [--adaptive-strength X]\n"
               "         [--noise-threshold X] [--min-samples N] [--max-render-time S]\n"
               "         [--adaptive-min N] [--shader-stats]\n"
               "         [--environment-is]\n"
               "         [--caustics] [--caustic-photons N]\n"
               "         [--caustic-radius F] [--caustic-bounces N]\n"
               "         [--caustic-vote-strength F] [--caustic-vote-cap F]\n"
               "         [--aovs beauty,normal,depth,material,albedo,noise,volumeDepth,density,temperature,flame,motion,position]\n"
               "         [--previous-camera X,Y,Z]\n"
               "         [--aov-dir DIR]\n"
               "         [--device-index N] [--gpu-memory-reserve MiB]\n"
               "         render a scene (Metal only; the CPU transport is the test oracle)\n"
               "  demo   [-o out.tga|out.exr] [same options]   render the built-in demo scene\n"
               "  materials [-o out.tga|out.exr] [same options]\n"
               "         render the material/texture showcase scene\n"
               "  debug  [demo|materials|scene.mrx] [--x N] [--y N] [--spp N] [--res WxH]\n"
               "         per-sample radiance and RNG state for one CPU pixel\n"
               "  bench <demo|materials|scene.mrx> [--spp N] [--res WxH]\n"
               "         [--film-scale 1|2|4] [--runs N] [--warmup N] [--prewarm-ms N]\n"
               "         write one JSONL timing/hash row (OV0 harness)\n"
               "  gpu|info [--device-index N] [--gpu-memory-reserve MiB]\n"
               "         print the Metal device census and the AG2 device config\n"
               "  inspect <scene.mrx>                                    print the item census\n"
               "  library <library.json|document.mtlx> [--add <scene.mrx> -o <out.mrx>]\n"
               "         inspect an imported shader library, or append its materials\n"
               "         to a scene and write the result\n"
               "  osl --selftest[=stdlib|context|texture|procedural]\n"
               "         OSL conformance: compile every reference row through\n"
               "         source -> IR -> MSL and report supported/refused/missing\n"
               "         (no suffix runs all four tables; no device is created)\n"
               "  osl-graph <shader.osl> [-o out.mrx]\n"
               "         parse a scalar OSL shader into native Value/math nodes\n"
               "         (docs/design/67; non-scalar bodies are refused)\n"
               "  live   --socket PATH | --stdio [--scene <scene.mrx|demo|materials>]\n"
               "         [--res WxH] [--spp N] [--slider 0..1] [--quality draft|normal|extended|high]\n"
               "         long-lived sidecar for the live render protocol\n"
               "         (docs/live-render-protocol.md)\n"
               "\n"
               "  .tga beauty is display-referred; .exr beauty is raw linear HDR.\n"
               "  Data passes are always linear float EXR.\n";
}

namespace {

// MeshRef.meshFile is resolved as-given first, then relative to the scene's
// directory. The CLI knows that directory; demo/materials pass "".
std::string directory_with_slash(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return "";
  return path.substr(0, slash + 1);
}

tetopath::Channel cflt(double v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kFloat;
  c.f = v;
  return c;
}

tetopath::Channel cint(long long v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kInt;
  c.i = v;
  return c;
}

tetopath::Channel cstr(const std::string& v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kString;
  c.s = v;
  return c;
}

tetopath::Channel cbool(bool v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kBool;
  c.b = v;
  return c;
}

tetopath::Channel ccolor(tetopath::Vec3 v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kColor;
  c.v = v;
  return c;
}

tetopath::Item* kernel_settings(tetopath::Scene* scene) {
  if (tetopath::Item* existing = scene->find_first("KernelSettings")) return existing;
  uint64_t next = 1;
  for (const auto& item : scene->items) next = std::max(next, item.id + 1);
  auto& added = scene->add(next, "KernelSettings", "kernelSettings");
  scene->by_id.clear();
  for (auto& item : scene->items) scene->by_id[item.id] = &item;
  return &added;
}

bool parse_int_value(const char* flag, const char* text, int* out,
                     std::string* err) {
  if (!text || !*text) {
    if (err) *err = std::string(flag) + " expects an integer";
    return false;
  }
  errno = 0;
  char* stop = nullptr;
  const long v = std::strtol(text, &stop, 10);
  if (errno == ERANGE || stop == text || !stop || *stop != '\0' ||
      v < std::numeric_limits<int>::min() ||
      v > std::numeric_limits<int>::max()) {
    if (err) *err = std::string(flag) + " expects an integer, got '" + text + "'";
    return false;
  }
  *out = int(v);
  return true;
}

bool parse_float_value(const char* flag, const char* text, double* out,
                       std::string* err) {
  if (!text || !*text) {
    if (err) *err = std::string(flag) + " expects a number";
    return false;
  }
  errno = 0;
  char* stop = nullptr;
  const double v = std::strtod(text, &stop);
  if (errno == ERANGE || stop == text || !stop || *stop != '\0' ||
      !std::isfinite(v)) {
    if (err) *err = std::string(flag) + " expects a finite number, got '" +
                    text + "'";
    return false;
  }
  *out = v;
  return true;
}

std::string lower_ascii(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

void print_data_passes(const tetopath::AovPlan& plan,
                       const tetopath::RenderStats& stats) {
  for (const auto& pass : plan.passes) {
    if (pass.channel == tetopath::kAovBeauty) continue;
    std::cout << "wrote " << pass.path << " (" << stats.width << "x"
              << stats.height << ", ";
    if (stats.sample_counts.empty()) {
      std::cout << stats.spp << " samples";
    } else {
      std::cout << "adaptive " << stats.min_samples << ".." << stats.max_samples
                << " spp";
    }
    std::cout << ") [" << tetopath::aov_channel_name(pass.channel) << "]\n";
  }
}

// ── benchmark helpers (OV0, docs/design/34) ────────────────────────────────

// Bit-exact FNV-1a over the linear film. The hash is a portable software-oracle
// gate only: hardware intersection may differ by a few ULP, so it is never
// compared against a Metal hash.
uint64_t hash_film(const std::vector<float>& rgb) {
  uint64_t h = 0xCBF29CE484222325ull;
  const unsigned char* bytes =
      reinterpret_cast<const unsigned char*>(rgb.data());
  const size_t count = rgb.size() * sizeof(float);
  for (size_t i = 0; i < count; ++i) {
    h ^= bytes[i];
    h *= 0x100000001B3ull;
  }
  return h;
}

double median_of(std::vector<double> values) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const size_t n = values.size();
  if (n % 2 == 1) return values[n / 2];
  return 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

double population_sd(const std::vector<double>& values, double mean) {
  if (values.empty()) return 0.0;
  double sum = 0.0;
  for (double v : values) sum += (v - mean) * (v - mean);
  return std::sqrt(sum / double(values.size()));
}

std::string json_string(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 2);
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out += c; break;
    }
  }
  return out;
}

// A deterministic many-light stress fixture. `n` equal-power point lights sit
// on a ring above the demo floor; intensity scales as 1/n so adding lights
// changes the cost, not the exposure. This is a timing fixture, not calibrated
// lighting: compare milliseconds, never absolute brightness, across N.
void add_bench_lights(tetopath::Scene* scene, int n) {
  if (!scene || n <= 0) return;
  for (int i = 0; i < n; ++i) {
    std::string err;
    tetopath::Item* light = tetopath::add_scene_light(
        scene, "PointLight", "bench_light_" + std::to_string(i + 1), &err);
    if (!light) return;
    const double angle = 2.0 * 3.14159265358979323846 * double(i) / double(n);
    const double radius = 3.2;
    const double y = 2.2 + 0.5 * std::sin(angle * 3.0);
    light->channel("position") =
        ccolor({radius * std::cos(angle), y, radius * std::sin(angle)});
    light->channel("color") = ccolor({1.0, 0.95, 0.9});
    light->channel("intensity") = cflt(20.0 / double(n));
    light->channel("shadows") = cbool(true);
  }
  scene->by_id.clear();
  for (auto& item : scene->items) scene->by_id[item.id] = &item;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) { usage(); return 2; }
  std::string verb = argv[1];
  if (verb == "-h" || verb == "--help") { usage(); return 0; }

  if (verb == "gpu" || verb == "info") {
    tetopath::DeviceConfig device_config;
    std::string parse_err;
    for (int i = 2; i < argc; ++i) {
      const std::string arg = argv[i];
      auto value = [&](const char* flag) -> const char* {
        if (i + 1 >= argc) {
          parse_err = std::string(flag) + " needs a value";
          return nullptr;
        }
        return argv[++i];
      };
      if (arg == "--device-index") {
        const char* v = value("--device-index");
        if (!v) break;
        if (!tetopath::parse_device_index(v, &device_config, &parse_err))
          break;
      } else if (arg == "--gpu-memory-reserve") {
        const char* v = value("--gpu-memory-reserve");
        if (!v) break;
        if (!tetopath::parse_memory_reserve_mib(v, &device_config, &parse_err))
          break;
      } else if (arg == "-h" || arg == "--help") {
        usage();
        return 0;
      } else {
        parse_err = "unknown option '" + arg + "'";
        break;
      }
    }
    if (!parse_err.empty()) {
      std::cerr << "error: " << parse_err << "\n";
      return 2;
    }
    std::string config_err;
    if (!tetopath::gpu_configure_device(device_config, &config_err)) {
      std::cerr << "error: " << config_err << "\n";
      return 1;
    }
    tetopath::GpuInfo info = tetopath::gpu_info();
    std::cout << "device config: "
              << tetopath::describe_device_config(device_config) << "\n";
    if (!info.available) {
      std::cout << "metal: unavailable\n";
      if (!info.error.empty()) std::cerr << "error: " << info.error << "\n";
      return 1;
    }
    std::cout << "metal: " << info.name << "\n"
              << "working set: " << (info.memory_bytes / (1024ull * 1024ull))
              << " MiB\n"
              << "budget: " << (info.working_set_budget_bytes / (1024ull * 1024ull))
              << " MiB\n";
    return 0;
  }

  // OV0 benchmark contract (docs/design/34 §4 OV0): one fixture, one config,
  // one JSONL row. The shell harness owns interleaving, repeats, and metadata;
  // this verb owns the in-process prewarm, discard warmups, measured runs, and
  // the raw timing range. Nothing here writes a display image or applies post.
  if (verb == "bench") {
    std::string fixture = argc >= 3 ? argv[2] : "";
    if (fixture.empty() || fixture[0] == '-') {
      std::cerr << "error: bench needs a fixture (demo, materials, or a scene "
                   ".mrx)\n";
      return 2;
    }
    std::string json_path = "-";
    std::string res = "640x360";
    int spp = 2, depth = -1, runs = 5, warmup = 2, repeat = 0, lights = 0;
    int spp_per_pass = 0, tg_x = 0, tg_y = 0, direct_mode = 2;
    bool environment_is = false;
    int film_scale = 1;
    int caustics = 0, caustic_photons = 1048576, caustic_bounces = 8;
    double caustic_radius = 0.004;
    double caustic_vote_strength = 0.0, caustic_vote_cap = 0.25;
    double prewarm_ms = 0.0;
    std::string traverse = "auto";
    bool force_cpu = false, gpu_flag = false, parse_ok = true;

    for (int i = 3; i < argc && parse_ok; ++i) {
      const std::string arg = argv[i];
      auto fail = [&](const std::string& msg) {
        std::cerr << "error: " << msg << "\n";
        parse_ok = false;
      };
      auto value = [&](const char* flag) -> const char* {
        if (i + 1 >= argc) {
          fail(std::string(flag) + " needs a value");
          return nullptr;
        }
        return argv[++i];
      };
      auto parse_int = [&](const char* flag, int* out) -> bool {
        const char* v = value(flag);
        if (!v) return false;
        std::string err;
        if (!parse_int_value(flag, v, out, &err)) {
          fail(err);
          return false;
        }
        return true;
      };

      if (arg == "--spp") {
        if (!parse_int("--spp", &spp)) break;
        if (spp < 1 || spp > 65536) { fail("--spp must be 1..65536"); break; }
      } else if (arg == "--res") {
        const char* v = value("--res");
        if (!v) break;
        res = v;
        int w = 0, h = 0;
        if (!tetopath::parse_resolution(res, &w, &h)) {
          fail("--res expects WxH with 1..16384 per axis, got '" + res + "'");
          break;
        }
        if (static_cast<long long>(w) * h > 67108864) {
          fail("--res exceeds the 67,108,864-pixel cap");
          break;
        }
      } else if (arg == "--film-scale") {
        if (!parse_int("--film-scale", &film_scale)) break;
        if (film_scale != 1 && film_scale != 2 && film_scale != 4) {
          fail("--film-scale must be 1, 2, or 4");
          break;
        }
      } else if (arg == "--depth") {
        if (!parse_int("--depth", &depth)) break;
        if (depth < 1 || depth > 8) { fail("--depth must be 1..8"); break; }
      } else if (arg == "--runs") {
        if (!parse_int("--runs", &runs)) break;
        if (runs < 1 || runs > 1000) { fail("--runs must be 1..1000"); break; }
      } else if (arg == "--warmup") {
        if (!parse_int("--warmup", &warmup)) break;
        if (warmup < 0 || warmup > 1000) {
          fail("--warmup must be 0..1000");
          break;
        }
      } else if (arg == "--prewarm-ms") {
        const char* v = value("--prewarm-ms");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--prewarm-ms", v, &prewarm_ms, &err)) {
          fail(err);
          break;
        }
        if (prewarm_ms < 0.0 || prewarm_ms > 600000.0) {
          fail("--prewarm-ms must be 0..600000");
          break;
        }
      } else if (arg == "--lights") {
        if (!parse_int("--lights", &lights)) break;
        if (lights < 0 || lights > 256) {
          fail("--lights must be 0..256");
          break;
        }
      } else if (arg == "--repeat") {
        if (!parse_int("--repeat", &repeat)) break;
        if (repeat < 0 || repeat > 100000) {
          fail("--repeat must be 0..100000");
          break;
        }
      } else if (arg == "--spp-per-pass") {
        if (!parse_int("--spp-per-pass", &spp_per_pass)) break;
        if (spp_per_pass < 1 || spp_per_pass > 256) {
          fail("--spp-per-pass must be 1..256");
          break;
        }
      } else if (arg == "--tg") {
        const char* v = value("--tg");
        if (!v) break;
        const std::string tg = v;
        const size_t x = tg.find('x');
        int a = 0, b = 0;
        if (x == std::string::npos ||
            !tetopath::parse_resolution(tg, &a, &b)) {
          fail("--tg expects WxH (e.g. 8x8), got '" + tg + "'");
          break;
        }
        if (a <= 0 || b <= 0 || a > 1024 || b > 1024 || a * b > 1024) {
          fail("--tg must be 1..1024 threads per group");
          break;
        }
        tg_x = a;
        tg_y = b;
      } else if (arg == "--direct") {
        if (!parse_int("--direct", &direct_mode)) break;
        if (direct_mode < 0 || direct_mode > 2) {
          fail("--direct must be 0 (BSDF-only), 1 (NEE-only), or 2 (MIS)");
          break;
        }
      } else if (arg == "--environment-is") {
        environment_is = true;
      } else if (arg == "--caustics") {
        caustics = 1;
      } else if (arg == "--caustic-photons") {
        if (!parse_int("--caustic-photons", &caustic_photons)) break;
        if (caustic_photons < 1024 || caustic_photons > 8388608) {
          fail("--caustic-photons must be 1024..8388608");
          break;
        }
      } else if (arg == "--caustic-radius") {
        const char* v = value("--caustic-radius");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--caustic-radius", v, &caustic_radius, &err)) {
          fail(err);
          break;
        }
        if (caustic_radius < 1e-5 || caustic_radius > 0.1) {
          fail("--caustic-radius must be in 1e-5..0.1");
          break;
        }
      } else if (arg == "--caustic-bounces") {
        if (!parse_int("--caustic-bounces", &caustic_bounces)) break;
        if (caustic_bounces < 1 || caustic_bounces > 32) {
          fail("--caustic-bounces must be 1..32");
          break;
        }
      } else if (arg == "--caustic-vote-strength") {
        const char* v = value("--caustic-vote-strength");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--caustic-vote-strength", v,
                               &caustic_vote_strength, &err)) {
          fail(err);
          break;
        }
        if (caustic_vote_strength < 0.0 || caustic_vote_strength > 1.0) {
          fail("--caustic-vote-strength must be in 0..1");
          break;
        }
      } else if (arg == "--caustic-vote-cap") {
        const char* v = value("--caustic-vote-cap");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--caustic-vote-cap", v, &caustic_vote_cap,
                               &err)) {
          fail(err);
          break;
        }
        if (caustic_vote_cap < 0.0 || caustic_vote_cap > 1.0) {
          fail("--caustic-vote-cap must be in 0..1");
          break;
        }
      } else if (arg == "--json") {
        const char* v = value("--json");
        if (!v) break;
        if (!*v) { fail("--json needs a non-empty path"); break; }
        json_path = v;
      } else if (arg == "--traverse") {
        const char* v = value("--traverse");
        if (!v) break;
        traverse = v;
        if (traverse != "auto" && traverse != "sw" && traverse != "hw") {
          fail("--traverse expects auto, sw, or hw, got '" + traverse + "'");
          break;
        }
      } else if (arg == "--cpu") {
        force_cpu = true;
      } else if (arg == "--gpu") {
        gpu_flag = true;
      } else if (arg == "-h" || arg == "--help") {
        std::cout
            << "tetopath bench <demo|materials|scene.mrx> [options]\n"
               "  --spp N --res WxH --depth N --warmup N --runs N\n"
               "  --prewarm-ms N --lights N --repeat N --json PATH|-\n"
               "  --traverse auto|sw|hw --tg WxH --spp-per-pass N\n"
               "  --direct 0|1|2  (BSDF-only, NEE-only, MIS)\n"
               "  --environment-is  (environment luminance-CDF sampling)\n"
               "  --caustics --caustic-photons N --caustic-radius F\n"
               "  --caustic-bounces N\n"
               "  --cpu (hidden software oracle)\n"
               "  writes one JSONL benchmark row; no image or post stack\n";
        return 0;
      } else {
        fail("unknown bench option '" + arg + "'");
      }
    }
    if (!parse_ok) return 2;
    if (gpu_flag) {
      std::cerr << "error: --gpu is not supported: Metal is the only render "
                   "backend\n";
      return 2;
    }

    tetopath::Scene scene;
    if (fixture == "demo") {
      scene = tetopath::make_demo_scene();
    } else if (fixture == "materials") {
      scene = tetopath::make_material_scene();
    } else {
      std::FILE* f = std::fopen(fixture.c_str(), "rb");
      if (!f) {
        std::cerr << "error: cannot open " << fixture << "\n";
        return 1;
      }
      std::string text;
      char buf[65536];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
      std::fclose(f);
      std::string err;
      if (!scene.parse_from_text(text, &err)) {
        std::cerr << "error: parse: " << err << "\n";
        return 1;
      }
    }
    if (depth > 0) {
      tetopath::Item* ks = kernel_settings(&scene);
      ks->channel("maxDepth") = cint(depth);
    }
    add_bench_lights(&scene, lights);

    tetopath::RenderOptions opt;
    opt.spp = spp;
    opt.resolution_over = res;
    opt.film_scale = film_scale;
    opt.base_dir = directory_with_slash(fixture);
    opt.traversal = traverse == "sw" ? tetopath::TraversalMode::kSoftware
                     : traverse == "hw" ? tetopath::TraversalMode::kHardware
                                        : tetopath::TraversalMode::kAuto;
    opt.spp_per_pass = spp_per_pass;
    opt.threadgroup_x = tg_x;
    opt.threadgroup_y = tg_y;
    opt.direct_mode = direct_mode;
    opt.environment_is = environment_is;
    opt.caustics = caustics;
    opt.caustic_photons = caustic_photons;
    opt.caustic_radius_scale = caustic_radius;
    opt.caustic_max_bounces = caustic_bounces;
    opt.caustic_vote_strength = caustic_vote_strength;
    opt.caustic_vote_cap = caustic_vote_cap;

    tetopath::EnginePlan plan;
    std::string plan_err;
    tetopath::build_engine_plan(scene, opt.base_dir, &plan, &plan_err);
    if (!plan_err.empty()) {
      std::cerr << "error: bench plan: " << plan_err << "\n";
      return 1;
    }
    int triangle_count = 0;
    for (const tetopath::PlanMesh& mesh : plan.meshes) {
      if (mesh.mesh) triangle_count += int(mesh.mesh->tris.size());
    }

    const tetopath::GpuInfo gpu = tetopath::gpu_info();
    if (!force_cpu && !gpu.available) {
      std::cerr << "error: no Metal device for bench\n";
      return 1;
    }

    std::vector<float> rgb;
    tetopath::RenderStats stats;
    std::string render_err;
    auto render_once = [&]() -> bool {
      rgb.clear();
      stats = tetopath::RenderStats{};
      if (force_cpu || plan.nrc_enabled) {
        return tetopath::render_core(scene, opt, &rgb, &stats, &render_err);
      }
      return tetopath::gpu_render(scene, opt, &rgb, &stats, &render_err);
    };

    // Time-based prewarm: the lab's clock-state warmup is a wall-clock budget,
    // not a run count. The cap only stops a fixture that renders in ~0 ms from
    // spinning forever.
    int prewarm_runs = 0;
    double prewarm_actual_ms = 0.0;
    if (prewarm_ms > 0.0) {
      const auto t0 = std::chrono::steady_clock::now();
      while (prewarm_actual_ms < prewarm_ms && prewarm_runs < 100000) {
        if (!render_once()) {
          std::cerr << "error: bench prewarm: " << render_err << "\n";
          return 1;
        }
        ++prewarm_runs;
        prewarm_actual_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0)
                .count();
      }
    }

    for (int i = 0; i < warmup; ++i) {
      if (!render_once()) {
        std::cerr << "error: bench warmup: " << render_err << "\n";
        return 1;
      }
    }

    std::vector<double> metric_ms;
    std::vector<double> wall_ms;
    metric_ms.reserve(size_t(runs));
    wall_ms.reserve(size_t(runs));
    for (int i = 0; i < runs; ++i) {
      if (!render_once()) {
        std::cerr << "error: bench run " << (i + 1) << ": " << render_err
                  << "\n";
        return 1;
      }
      if (force_cpu) {
        metric_ms.push_back(stats.seconds * 1000.0);
      } else {
        metric_ms.push_back(stats.wait_seconds * 1000.0);
      }
      wall_ms.push_back(stats.seconds * 1000.0);
    }

    const double metric_median = median_of(metric_ms);
    const double metric_min =
        *std::min_element(metric_ms.begin(), metric_ms.end());
    const double metric_max =
        *std::max_element(metric_ms.begin(), metric_ms.end());
    const double metric_sd = population_sd(metric_ms, metric_median);
    const double wall_median = median_of(wall_ms);
    const double wall_min = *std::min_element(wall_ms.begin(), wall_ms.end());
    const double wall_max = *std::max_element(wall_ms.begin(), wall_ms.end());
    const uint64_t film_hash = hash_film(rgb);

    // H3: record the load/cache counters in the same row as the timing so a
    // warm-start comparison is self-describing.
    tetopath::ShaderLoadStats load_stats;
    if (!force_cpu) load_stats = tetopath::gpu_shader_stats();

    std::ostringstream row;
    row << std::fixed << std::setprecision(6);
    row << "{\"schema\":1"
        << ",\"fixture\":\"" << json_string(fixture) << "\""
        << ",\"backend\":\"" << (force_cpu ? "cpu" : "metal") << "\""
        << ",\"config\":\"" << (force_cpu ? "cpu" : traverse) << "\""
        << ",\"traversal\":\"" << (force_cpu ? "cpu" : stats.traversal) << "\""
        << ",\"device\":\""
        << json_string(force_cpu ? std::string("cpu-oracle") : gpu.name) << "\""
        << ",\"width\":" << stats.width << ",\"height\":" << stats.height
        << ",\"film_scale\":" << stats.film_scale
        << ",\"internal_width\":" << stats.internal_width
        << ",\"internal_height\":" << stats.internal_height
        << ",\"spp\":" << spp << ",\"bounces\":" << plan.bounces
        << ",\"sample_offset\":" << opt.sample_offset << ",\"repeat\":" << repeat
        << ",\"runs\":" << runs << ",\"warmup\":" << warmup
        << ",\"prewarm_ms\":" << prewarm_ms
        << ",\"prewarm_runs\":" << prewarm_runs
        << ",\"prewarm_actual_ms\":" << prewarm_actual_ms
        << ",\"metric\":\"" << (force_cpu ? "cpu_wall_ms" : "gpu_wait_ms")
        << "\""
        << ",\"ms_min\":" << metric_min << ",\"ms_median\":" << metric_median
        << ",\"ms_max\":" << metric_max << ",\"ms_sd\":" << metric_sd
        << ",\"wall_ms_min\":" << wall_min
        << ",\"wall_ms_median\":" << wall_median
        << ",\"wall_ms_max\":" << wall_max
        << ",\"samples\":" << stats.samples
        << ",\"triangles\":" << triangle_count
        << ",\"threadgroup\":\"" << (tg_x > 0 ? std::to_string(tg_x) + "x" +
                                                     std::to_string(tg_y)
                                               : std::string("auto"))
        << "\""
        << ",\"spp_per_pass\":" << (spp_per_pass > 0 ? spp_per_pass : 0)
        << ",\"direct_mode\":" << direct_mode
        << ",\"environment_is\":" << (environment_is ? "true" : "false")
        << ",\"caustics\":" << (caustics != 0 ? "true" : "false")
        << ",\"caustic_photons\":" << caustic_photons
        << ",\"caustic_radius\":" << caustic_radius
        << ",\"caustic_bounces\":" << caustic_bounces
        << ",\"caustic_vote_strength\":" << caustic_vote_strength
        << ",\"caustic_vote_cap\":" << caustic_vote_cap
        << ",\"caustic_environment_photons\":"
        << stats.caustic_environment_photons
        << ",\"caustic_deposited\":" << stats.caustic_deposited
        << ",\"caustic_votes\":" << stats.caustic_votes
        << ",\"caustic_votes_total\":" << stats.caustic_votes_total
        << ",\"caustic_build_ms\":" << stats.caustic_build_ms
        << ",\"nrc\":\"" << json_string(stats.nrc) << "\""
        << ",\"nrc_queries\":" << stats.nrc_queries
        << ",\"nrc_training_samples\":" << stats.nrc_training_samples
        << ",\"nrc_training_steps\":" << stats.nrc_training_steps
        << ",\"frame_index\":" << stats.frame_index
        << ",\"volume_steps\":" << stats.volume_steps
        << ",\"volume_shadow_steps\":" << stats.volume_shadow_steps
        << ",\"volume_fields\":" << stats.volume_fields
        << ",\"volume_bytes\":" << stats.volume_bytes
        << ",\"as_build_ms\":" << stats.as_build_ms
        << ",\"as_primitives\":" << stats.as_primitives
        << ",\"as_reused\":" << (stats.as_reused ? "true" : "false")
        << ",\"image_upload_ms\":" << stats.image_upload_ms
        << ",\"image_bytes\":" << stats.image_bytes
        << ",\"images_reused\":" << (stats.images_reused ? "true" : "false")
        << ",\"pso_created\":" << load_stats.pso_created
        << ",\"pso_compiled\":" << load_stats.pso_compiled
        << ",\"pso_compile_ms\":" << load_stats.compile_ms
        << ",\"archive\":\""
        << (load_stats.archive_enabled
                ? "enabled"
                : (load_stats.archive_disabled ? "disabled" : "off"))
        << "\""
        << ",\"archive_hits\":" << load_stats.archive_hits
        << ",\"archive_misses\":" << load_stats.archive_misses
        << ",\"archive_added\":" << load_stats.archive_added
        << ",\"analytic_lights\":" << plan.lights.size()
        << ",\"hash\":\"0x" << std::hex << std::setw(16)
        << std::setfill('0') << film_hash << std::dec << "\"}";

    if (json_path == "-") {
      std::cout << row.str() << "\n";
    } else {
      std::ofstream out(json_path, std::ios::binary | std::ios::app);
      if (!out) {
        std::cerr << "error: cannot write " << json_path << "\n";
        return 1;
      }
      out << row.str() << "\n";
    }
    return 0;
  }

  if (verb == "live") {
    tetopath::LiveServerOptions options;
    bool stdio = false;
    bool parse_ok = true;
    for (int i = 2; i < argc && parse_ok; ++i) {
      const std::string arg = argv[i];
      auto fail = [&](const std::string& message) {
        std::cerr << "error: " << message << "\n";
        parse_ok = false;
      };
      auto value = [&](const char* flag) -> const char* {
        if (i + 1 >= argc) {
          fail(std::string(flag) + " needs a value");
          return nullptr;
        }
        return argv[++i];
      };
      if (arg == "--socket") {
        const char* v = value("--socket");
        if (!v) break;
        options.socket_path = v;
      } else if (arg == "--stdio") {
        stdio = true;
      } else if (arg == "--scene") {
        const char* v = value("--scene");
        if (!v) break;
        options.scene_path = v;
      } else if (arg == "--res") {
        const char* v = value("--res");
        if (!v) break;
        int w = 0, h = 0;
        if (!tetopath::parse_resolution(v, &w, &h)) {
          fail("--res expects WxH with 1..16384 per axis, got '" +
               std::string(v) + "'");
          break;
        }
        options.resolution = v;
      } else if (arg == "--spp") {
        const char* v = value("--spp");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--spp", v, &options.spp, &err)) {
          fail(err);
          break;
        }
        if (options.spp < 0 || options.spp > 65536) {
          fail("--spp must be 0..65536 (0 = profile budget)");
          break;
        }
      } else if (arg == "--slider") {
        const char* v = value("--slider");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--slider", v, &options.slider, &err)) {
          fail(err);
          break;
        }
        if (options.slider < 0.0 || options.slider > 1.0) {
          fail("--slider must be in 0..1");
          break;
        }
      } else if (arg == "--quality") {
        const char* v = value("--quality");
        if (!v) break;
        options.quality = v;
      } else if (arg == "--publish-ms") {
        const char* v = value("--publish-ms");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--publish-ms", v, &options.publish_interval_ms,
                             &err)) {
          fail(err);
          break;
        }
        if (options.publish_interval_ms < 0) {
          fail("--publish-ms must be >= 0");
          break;
        }
      } else if (arg == "--frames") {
        const char* v = value("--frames");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--frames", v, &options.frame_limit, &err)) {
          fail(err);
          break;
        }
        if (options.frame_limit < 0) {
          fail("--frames must be >= 0");
          break;
        }
      } else if (arg == "--cpu") {
        options.use_cpu = true;
      } else if (arg == "-h" || arg == "--help") {
        usage();
        return 0;
      } else {
        fail("unknown live option '" + arg + "'");
        break;
      }
    }
    if (!parse_ok) return 2;
    if (stdio) {
      if (!options.socket_path.empty()) {
        std::cerr << "error: --stdio and --socket are mutually exclusive\n";
        return 2;
      }
      options.input_fd = 0;
      options.output_fd = 1;
    } else if (options.socket_path.empty()) {
      std::cerr << "error: live needs --socket <path> or --stdio\n";
      return 2;
    }
    return tetopath::run_live_server(options);
  }

  // Diagnostic: per-sample linear radiance and RNG state for one pixel
  // (merge slice P2/M9). This is the CPU oracle only and is deterministic
  // across runs; it never writes an image.
  if (verb == "debug") {
    std::string source = "demo";
    std::string res = "256x256";
    int x = 0, y = 0, spp = 16, depth = -1;
    std::string parse_err;
    for (int i = 2; i < argc; ++i) {
      const std::string arg = argv[i];
      auto value = [&](const char* flag) -> const char* {
        if (i + 1 >= argc) {
          parse_err = std::string(flag) + " needs a value";
          return nullptr;
        }
        return argv[++i];
      };
      auto parse_int = [&](const char* flag, int* out) -> bool {
        const char* v = value(flag);
        if (!v) return false;
        std::string err;
        if (!parse_int_value(flag, v, out, &err)) {
          parse_err = err;
          return false;
        }
        return true;
      };
      if (arg == "--x") {
        if (!parse_int("--x", &x)) break;
        if (x < 0) { parse_err = "--x must be non-negative"; break; }
      } else if (arg == "--y") {
        if (!parse_int("--y", &y)) break;
        if (y < 0) { parse_err = "--y must be non-negative"; break; }
      } else if (arg == "--spp") {
        if (!parse_int("--spp", &spp)) break;
        if (spp < 1 || spp > 65536) {
          parse_err = "--spp must be 1..65536";
          break;
        }
      } else if (arg == "--depth") {
        if (!parse_int("--depth", &depth)) break;
        if (depth < 1 || depth > 256) {
          parse_err = "--depth must be 1..256";
          break;
        }
      } else if (arg == "--res") {
        const char* v = value("--res");
        if (!v) break;
        res = v;
        int w = 0, h = 0;
        if (!tetopath::parse_resolution(res, &w, &h)) {
          parse_err = "--res expects WxH with 1..16384 per axis, got '" + res +
                      "'";
          break;
        }
      } else if (arg == "-h" || arg == "--help") {
        usage();
        return 0;
      } else if (!arg.empty() && arg[0] == '-') {
        parse_err = "unknown option '" + arg + "'";
        break;
      } else {
        if (source != "demo") {
          parse_err = "only one debug source is supported";
          break;
        }
        source = arg;
      }
    }
    if (!parse_err.empty()) {
      std::cerr << "error: " << parse_err << "\n";
      return 2;
    }

    tetopath::Scene scene;
    if (source == "demo") {
      scene = tetopath::make_demo_scene();
    } else if (source == "materials") {
      scene = tetopath::make_material_scene();
    } else {
      std::FILE* f = std::fopen(source.c_str(), "rb");
      if (!f) {
        std::cerr << "error: cannot open " << source << "\n";
        return 1;
      }
      std::string text;
      char buf[65536];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
      std::fclose(f);
      std::string err;
      if (!scene.parse_from_text(text, &err)) {
        std::cerr << "error: parse: " << err << "\n";
        return 1;
      }
    }
    if (depth > 0) kernel_settings(&scene)->channel("maxDepth") = cint(depth);

    int width = 0, height = 0;
    if (!tetopath::parse_resolution(res, &width, &height)) {
      std::cerr << "error: --res expects WxH\n";
      return 2;
    }
    if (x >= width || y >= height) {
      std::cerr << "error: --x/--y must be inside " << res << "\n";
      return 2;
    }

    tetopath::RenderOptions opt;
    opt.spp = spp;
    opt.resolution_over = res;
    opt.debug_x = x;
    opt.debug_y = y;
    opt.debug_sample = [](const tetopath::DebugSample& sample) {
      std::printf(
          "sample %2d: rgb=(%.6f, %.6f, %.6f) state=0x%016llx%016llx\n",
          sample.sample, sample.radiance.x, sample.radiance.y,
          sample.radiance.z,
          static_cast<unsigned long long>(sample.rng_state0),
          static_cast<unsigned long long>(sample.rng_state1));
    };
    std::vector<float> rgb;
    tetopath::RenderStats stats;
    std::string err;
    if (!tetopath::render_core(scene, opt, &rgb, &stats, &err)) {
      std::cerr << "error: " << err << "\n";
      return 1;
    }
    return 0;
  }

  if (verb == "render" || verb == "demo" || verb == "materials") {
    std::string scene_path, out = "beauty.tga";
    bool out_given = false;
    int spp = 0, depth = -1;
    // TV0: -1 = use the scene's Volume.frame; >= 0 overrides it for this
    // render. Not the live `--frames` publish limit.
    int frame_index = -1;
    int film_scale = 1;
    double exposure = -1.0;
    std::string res, display, aovs, aov_dir;
    // P4 motion guide: previous camera position for translation-only
    // reprojection. Only meaningful when `motion` is in `--aovs`.
    tetopath::Vec3 previous_camera{0, 0, 0};
    bool has_previous_camera = false;
    bool dither = false;
    bool adaptive = false;
    double adaptive_strength = -1.0;
    int adaptive_min = -1;
    // TetoRender-compatible sampling surface. `--noise-threshold` and
    // `--min-samples` are aliases of the existing adaptive knobs;
    // `--max-render-time` is parsed and reported but not enforced in the loop
    // (the documented limitation in design/90 M1).
    double max_render_time = -1.0;
    // --cpu is the hidden oracle switch: it runs the CPU transport so tests
    // and parity harnesses can compare against Metal. It is not a render mode
    // and is deliberately absent from the usage text (docs/design/29 §0).
    bool force_cpu = false, gpu_flag = false;
    bool shader_stats = false;
    // Environment luminance-CDF importance sampling (docs/design/66 §6.2).
    bool environment_is = false;
    // OV3.5 production caustic map (docs/design/36).
    int caustics = 0;
    int caustic_photons = 1048576;
    double caustic_radius = 0.004;
    int caustic_bounces = 8;
    double caustic_vote_strength = 0.0;
    double caustic_vote_cap = 0.25;
    // AG2 host device configuration (merge slice P2/M2). Defaults preserve the
    // historical system-default device and pixel output.
    tetopath::DeviceConfig device_config;
    bool parse_ok = true;

    // Strict argument parsing: a typo must not silently render a different
    // configuration, and a missing value must not be consumed as a path.
    for (int i = 2; i < argc && parse_ok; ++i) {
      const std::string arg = argv[i];
      auto fail = [&](const std::string& msg) {
        std::cerr << "error: " << msg << "\n";
        parse_ok = false;
      };
      auto value = [&](const char* flag) -> const char* {
        if (i + 1 >= argc) {
          fail(std::string(flag) + " needs a value");
          return nullptr;
        }
        return argv[++i];
      };

      if (arg == "-o") {
        const char* v = value("-o");
        if (!v) break;
        if (!*v) { fail("-o needs a non-empty path"); break; }
        out = v;
        out_given = true;
      } else if (arg == "--spp") {
        const char* v = value("--spp");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--spp", v, &spp, &err)) { fail(err); break; }
        if (spp < 0 || spp > 65536) { fail("--spp must be 0..65536"); break; }
      } else if (arg == "--res") {
        const char* v = value("--res");
        if (!v) break;
        res = v;
        int w = 0, h = 0;
        if (!tetopath::parse_resolution(res, &w, &h)) {
          fail("--res expects WxH with 1..16384 per axis, got '" + res + "'");
          break;
        }
        if (static_cast<long long>(w) * h > 67108864) {
          fail("--res exceeds the 67,108,864-pixel cap");
          break;
        }
      } else if (arg == "--film-scale") {
        const char* v = value("--film-scale");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--film-scale", v, &film_scale, &err)) {
          fail(err);
          break;
        }
        if (film_scale != 1 && film_scale != 2 && film_scale != 4) {
          fail("--film-scale must be 1, 2, or 4");
          break;
        }
      } else if (arg == "--frame-index") {
        const char* v = value("--frame-index");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--frame-index", v, &frame_index, &err)) {
          fail(err);
          break;
        }
        if (frame_index < 0 || frame_index > 1000000) {
          fail("--frame-index must be in 0..1000000");
          break;
        }
      } else if (arg == "--depth") {
        const char* v = value("--depth");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--depth", v, &depth, &err)) { fail(err); break; }
        if (depth < 1 || depth > 8) { fail("--depth must be 1..8"); break; }
      } else if (arg == "--exposure") {
        const char* v = value("--exposure");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--exposure", v, &exposure, &err)) {
          fail(err);
          break;
        }
        if (exposure < 0.0 || exposure > 1000000.0) {
          fail("--exposure must be in 0..1000000");
          break;
        }
      } else if (arg == "--display") {
        const char* v = value("--display");
        if (!v) break;
        display = v;
        const std::string canonical = lower_ascii(display);
        if (canonical != "linear" && canonical != "srgb" &&
            canonical != "aces" && canonical != "srgb709" &&
            canonical != "filmic" && canonical != "agx") {
          fail("--display expects Linear, sRGB, ACES, sRGB709, Filmic, or "
               "AgX, got '" +
               display + "'");
          break;
        }
      } else if (arg == "--dither") {
        dither = true;
      } else if (arg == "--adaptive") {
        adaptive = true;
      } else if (arg == "--adaptive-strength") {
        const char* v = value("--adaptive-strength");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--adaptive-strength", v, &adaptive_strength, &err)) {
          fail(err);
          break;
        }
        if (adaptive_strength <= 0.0 || adaptive_strength > 1.0) {
          fail("--adaptive-strength must be in (0, 1]");
          break;
        }
      } else if (arg == "--adaptive-min") {
        const char* v = value("--adaptive-min");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--adaptive-min", v, &adaptive_min, &err)) {
          fail(err);
          break;
        }
        if (adaptive_min < 2 || adaptive_min > 1000000) {
          fail("--adaptive-min must be 2..1000000");
          break;
        }
      } else if (arg == "--noise-threshold") {
        const char* v = value("--noise-threshold");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--noise-threshold", v, &adaptive_strength,
                               &err)) {
          fail(err);
          break;
        }
        if (adaptive_strength <= 0.0 || adaptive_strength > 1.0) {
          fail("--noise-threshold must be in (0, 1]");
          break;
        }
      } else if (arg == "--min-samples") {
        const char* v = value("--min-samples");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--min-samples", v, &adaptive_min, &err)) {
          fail(err);
          break;
        }
        if (adaptive_min < 2 || adaptive_min > 1000000) {
          fail("--min-samples must be 2..1000000");
          break;
        }
      } else if (arg == "--max-render-time") {
        const char* v = value("--max-render-time");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--max-render-time", v, &max_render_time,
                               &err)) {
          fail(err);
          break;
        }
        if (max_render_time < 0.0 || max_render_time > 86400.0) {
          fail("--max-render-time must be in 0..86400 seconds");
          break;
        }
      } else if (arg == "--device-index") {
        const char* v = value("--device-index");
        if (!v) break;
        std::string err;
        if (!tetopath::parse_device_index(v, &device_config, &err)) {
          fail(err);
          break;
        }
      } else if (arg == "--gpu-memory-reserve") {
        const char* v = value("--gpu-memory-reserve");
        if (!v) break;
        std::string err;
        if (!tetopath::parse_memory_reserve_mib(v, &device_config, &err)) {
          fail(err);
          break;
        }
      } else if (arg == "--aovs") {
        const char* v = value("--aovs");
        if (!v) break;
        aovs = v;
      } else if (arg == "--aov-dir") {
        const char* v = value("--aov-dir");
        if (!v) break;
        aov_dir = v;
      } else if (arg == "--previous-camera") {
        const char* v = value("--previous-camera");
        if (!v) break;
        double px = 0.0, py = 0.0, pz = 0.0;
        if (std::sscanf(v, "%lf,%lf,%lf", &px, &py, &pz) != 3) {
          fail("--previous-camera expects X,Y,Z");
          break;
        }
        previous_camera = tetopath::Vec3{px, py, pz};
        has_previous_camera = true;
      } else if (arg == "--cpu") {
        force_cpu = true;
      } else if (arg == "--gpu") {
        gpu_flag = true;
      } else if (arg == "--shader-stats") {
        shader_stats = true;
      } else if (arg == "--environment-is") {
        environment_is = true;
      } else if (arg == "--caustics") {
        caustics = 1;
      } else if (arg == "--caustic-photons") {
        const char* v = value("--caustic-photons");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--caustic-photons", v, &caustic_photons, &err)) {
          fail(err);
          break;
        }
        if (caustic_photons < 1024 || caustic_photons > 8388608) {
          fail("--caustic-photons must be 1024..8388608");
          break;
        }
      } else if (arg == "--caustic-radius") {
        const char* v = value("--caustic-radius");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--caustic-radius", v, &caustic_radius, &err)) {
          fail(err);
          break;
        }
        if (caustic_radius < 1e-5 || caustic_radius > 0.1) {
          fail("--caustic-radius must be in 1e-5..0.1");
          break;
        }
      } else if (arg == "--caustic-bounces") {
        const char* v = value("--caustic-bounces");
        if (!v) break;
        std::string err;
        if (!parse_int_value("--caustic-bounces", v, &caustic_bounces, &err)) {
          fail(err);
          break;
        }
        if (caustic_bounces < 1 || caustic_bounces > 32) {
          fail("--caustic-bounces must be 1..32");
          break;
        }
      } else if (arg == "--caustic-vote-strength") {
        const char* v = value("--caustic-vote-strength");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--caustic-vote-strength", v,
                               &caustic_vote_strength, &err)) {
          fail(err);
          break;
        }
        if (caustic_vote_strength < 0.0 || caustic_vote_strength > 1.0) {
          fail("--caustic-vote-strength must be in 0..1");
          break;
        }
      } else if (arg == "--caustic-vote-cap") {
        const char* v = value("--caustic-vote-cap");
        if (!v) break;
        std::string err;
        if (!parse_float_value("--caustic-vote-cap", v, &caustic_vote_cap,
                               &err)) {
          fail(err);
          break;
        }
        if (caustic_vote_cap < 0.0 || caustic_vote_cap > 1.0) {
          fail("--caustic-vote-cap must be in 0..1");
          break;
        }
      } else if (arg == "-h" || arg == "--help") {
        usage();
        return 0;
      } else if (!arg.empty() && arg[0] == '-') {
        fail("unknown option '" + arg + "'");
      } else {
        if (verb != "render") {
          fail(verb + " does not take a scene path");
          break;
        }
        if (!scene_path.empty()) {
          fail("only one scene path is supported");
          break;
        }
        scene_path = arg;
      }
    }

    if (!parse_ok) return 2;
    if (verb == "render" && scene_path.empty()) {
      std::cerr << "error: render needs a scene path\n";
      return 2;
    }
    if (gpu_flag) {
      std::cerr << "error: --gpu is not supported: Metal is the only render backend\n";
      return 2;
    }
    // AG2 host device configuration (merge slice P2/M2). Install the descriptor
    // before the supervisor initializes the Metal pipeline. The default
    // descriptor selects `MTLCreateSystemDefaultDevice()` exactly as before, so
    // the no-flag path stays byte-identical.
    {
      std::string device_err;
      if (!tetopath::gpu_configure_device(device_config, &device_err)) {
        std::cerr << "error: " << device_err << "\n";
        return 1;
      }
    }
    tetopath::Scene scene;
    if (verb == "demo") {
      scene = tetopath::make_demo_scene();
    } else if (verb == "materials") {
      scene = tetopath::make_material_scene();
    } else {
      std::FILE* f = std::fopen(scene_path.c_str(), "rb");
      if (!f) { std::cerr << "error: cannot open " << scene_path << "\n"; return 1; }
      std::string text;
      char buf[65536];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
      std::fclose(f);
      std::string err;
      if (!scene.parse_from_text(text, &err)) {
        std::cerr << "error: parse: " << err << "\n";
        return 1;
      }
    }

    if (depth > 0 || exposure >= 0.0 || !display.empty() || dither ||
        adaptive || adaptive_strength >= 0.0 || adaptive_min >= 0) {
      tetopath::Item* ks = kernel_settings(&scene);
      if (depth > 0) ks->channel("maxDepth") = cint(depth);
      if (exposure >= 0.0) ks->channel("exposure") = cflt(exposure);
      if (!display.empty()) ks->channel("display") = cstr(display);
      if (dither) ks->channel("dither") = cbool(true);
      if (adaptive) ks->channel("adaptive") = cbool(true);
      if (adaptive_strength >= 0.0)
        ks->channel("adaptiveStrength") = cflt(adaptive_strength);
      if (adaptive_min >= 0)
        ks->channel("adaptiveMinSamples") = cint(adaptive_min);
    }

    tetopath::AovPlan aov_plan;
    std::string aov_err;
    if (!tetopath::build_aov_plan(scene, out_given ? out : std::string(), aovs, aov_dir,
                              &aov_plan, &aov_err)) {
      std::cerr << "error: " << aov_err << "\n";
      return 1;
    }
    out = aov_plan.beauty_path;

    // The CLI no longer owns the backend/render/post lifecycle: the supervisor
    // runs the generation and the file stage consumes the final linear frame.
    bool stage_ok = false;
    std::string stage_err, display_note;
    tetopath::RenderSupervisor supervisor(
        {}, {},
        [&](const tetopath::RenderResult& result) {
          tetopath::RenderFrame frame;
          frame.linear = result.linear;
          frame.width = result.width;
          frame.height = result.height;
          frame.aovs = result.aovs;
          stage_ok = tetopath::write_render_files(scene, aov_plan, frame,
                                                  &display_note, &stage_err);
        });

    tetopath::SupervisorConfig config;
    config.spp = spp;
    config.resolution = res;
    config.film_scale = film_scale;
    config.frame_index = frame_index;
    config.aov_mask = aov_plan.mask;
    config.previous_camera = previous_camera;
    config.has_previous_camera = has_previous_camera;
    config.backend = force_cpu ? tetopath::SupervisorBackend::kCpu
                               : tetopath::SupervisorBackend::kMetal;
    config.label = verb;
    if (!scene_path.empty()) config.base_dir = directory_with_slash(scene_path);
    // The neural radiance cache is implemented by the CPU oracle in this
    // slice; selecting it must not leave the Metal backend to reject the
    // generation after the scene loads. The engine plan is the same one the
    // backends build, so the scene knob is read exactly once.
    tetopath::EnginePlan engine_plan;
    std::string engine_err;
    tetopath::build_engine_plan(scene, config.base_dir, &engine_plan,
                                &engine_err, nullptr, frame_index);
    if (!engine_plan.error.empty()) {
      std::cerr << "error: " << engine_plan.error << "\n";
      return 1;
    }
    if (engine_plan.nrc_enabled)
      config.backend = tetopath::SupervisorBackend::kCpu;
    config.allow_cpu_fallback = false;
    config.environment_is = environment_is;
    config.caustics = caustics;
    config.caustic_photons = caustic_photons;
    config.caustic_radius_scale = caustic_radius;
    config.caustic_max_bounces = caustic_bounces;
    config.caustic_vote_strength = caustic_vote_strength;
    config.caustic_vote_cap = caustic_vote_cap;
    supervisor.start(scene, config);
    supervisor.wait();

    const tetopath::SupervisorStatus status = supervisor.status();
    if (status.state != tetopath::SupervisorState::kDone) {
      std::cerr << "error: "
                << (status.error.empty() ? "render did not complete"
                                         : status.error)
                << "\n";
      return 1;
    }
    if (!stage_ok) {
      std::cerr << "error: " << stage_err << "\n";
      return 1;
    }

    const tetopath::RenderStats& stats = status.stats;
    const std::string backend =
        status.backend == "metal" ? "metal — " + tetopath::gpu_info().name
                                  : "cpu oracle";
    std::cout << "wrote " << out << " (" << stats.width << "x" << stats.height << ", "
              << stats.samples << " samples";
    if (!stats.sample_counts.empty())
      std::cout << ", adaptive " << stats.min_samples << ".." << stats.max_samples
                << " spp";
    std::cout << ", " << stats.seconds << "s) [" << backend << ", "
              << display_note << "]\n";
    std::cout << "stats: spp " << stats.spp << ", completed "
              << stats.completed_samples << ", adaptive "
              << (stats.sample_counts.empty() ? "off" : "on") << " ["
              << stats.min_samples << ".." << stats.max_samples << "], "
              << stats.seconds << "s";
    if (stats.seconds > 0.0)
      std::cout << ", " << static_cast<long long>(stats.samples / stats.seconds)
                << " samples/s";
    if (device_config.selection != tetopath::DeviceSelection::kSystemDefault ||
        device_config.memory_reserve_bytes != 0)
      std::cout << ", device "
                << tetopath::describe_device_config(device_config);
    if (max_render_time > 0.0)
      std::cout << ", max-render-time " << max_render_time
                << "s requested (not enforced; documented limitation)";
    std::cout << "\n";
    if (config.environment_is) {
      std::cout << "environment: luminance-CDF importance sampling "
                   "(solid-angle pdf, MIS)\n";
    }
    if (stats.caustics != "off") {
      std::cout << "caustics: " << stats.caustics << ", "
                << stats.caustic_photons << " photons requested, "
                << stats.caustic_environment_photons << " from the environment, "
                << stats.caustic_deposited << " deposited, "
                << stats.caustic_grid_buckets << " buckets, "
                << stats.caustic_build_ms << " ms build\n";
    }
    if (stats.nrc != "off") {
      std::cout << "nrc: " << stats.nrc << ", " << stats.nrc_training_samples
                << " training samples, " << stats.nrc_training_steps
                << " steps, " << stats.nrc_queries << " queries\n";
    }
    if (stats.volume_fields > 0) {
      std::cout << "volume: frame " << stats.frame_index << ", "
                << stats.volume_fields << " fields, " << stats.volume_bytes
                << " bytes, " << stats.volume_steps << " camera steps, "
                << stats.volume_shadow_steps << " shadow steps\n";
    }

    if (shader_stats) {
      if (status.backend != "metal") {
        std::cout << "shader: cpu oracle (no Metal pipeline)\n";
      } else {
        const tetopath::ShaderLoadStats s = tetopath::gpu_shader_stats();
        std::cout << "shader: " << (s.ready ? "ready" : "error") << ", "
                  << s.entries << " entries, " << s.pso_count << " PSOs ("
                  << s.pso_created << " created, " << s.pso_compiled
                  << " compiled, " << s.compile_ms << " ms compile, cap "
                  << s.variant_cap << "), locate " << s.locate_ms
                  << " ms, library " << s.library_ms << " ms, manifest "
                  << s.manifest_ms << " ms, prewarm " << s.prewarm_ms
                  << " ms, first dispatch " << s.first_dispatch_ms << " ms\n";
        if (!s.contract_hash.empty()) std::cout << "  contract " << s.contract_hash << "\n";
        if (s.archive_enabled) {
          std::cout << "  archive hits " << s.archive_hits << ", misses "
                    << s.archive_misses << ", added " << s.archive_added
                    << ", path " << s.archive_path << "\n";
        } else {
          std::cout << "  archive "
                    << (s.archive_disabled ? "disabled" : "off") << "\n";
        }
        if (!s.error.empty()) std::cout << "  error: " << s.error << "\n";
      }
    }

    print_data_passes(aov_plan, stats);
    return 0;
  }

  if (verb == "library") {
    if (argc < 3) {
      std::cerr << "error: library needs a library .json path\n";
      return 2;
    }
    std::string path = argv[2];
    std::string add_scene;
    std::string output;
    for (int i = 3; i < argc; ++i) {
      if (!std::strcmp(argv[i], "--add") && i + 1 < argc) add_scene = argv[++i];
      else if (!std::strcmp(argv[i], "-o") && i + 1 < argc) output = argv[++i];
      else {
        std::cerr << "error: unknown library option " << argv[i] << "\n";
        return 2;
      }
    }
    if (!add_scene.empty() && output.empty()) {
      std::cerr << "error: library --add needs -o <scene.mrx>\n";
      return 2;
    }

    tetopath::MaterialLibrary library;
    std::string err;
    const bool materialx =
        path.size() >= 5 &&
        [&] {
          std::string extension = path.substr(path.size() - 5);
          std::transform(extension.begin(), extension.end(), extension.begin(),
                         [](unsigned char c) {
                           return static_cast<char>(std::tolower(c));
                         });
          return extension == ".mtlx";
        }();
    const bool loaded = materialx
                            ? tetopath::import_materialx_file(path, &library,
                                                              &err)
                            : tetopath::load_library_file(path, &library, &err);
    if (!loaded) {
      std::cerr << "error: " << err << "\n";
      return 1;
    }
    std::cout << path << ": " << library.entries.size() << " entries, "
              << library.approximation_count() << " approximations, "
              << library.unsupported_count() << " unsupported, "
              << library.unresolved_asset_count() << " unresolved assets\n";
    for (const tetopath::LibraryEntry& entry : library.entries) {
      std::string model = "?";
      if (const tetopath::Item* root = entry.root_item())
        if (const tetopath::Channel* c = root->find("model"))
          if (c->type == tetopath::Channel::kString) model = c->s;
      std::cout << "  " << entry.id << "  " << model << "  "
                << entry.items.size() << " items  "
                << entry.approximations.size() << " approximations  "
                << entry.unsupported.size() << " unsupported\n";
    }

    if (add_scene.empty()) return 0;

    std::ifstream input(add_scene, std::ios::binary);
    if (!input) {
      std::cerr << "error: cannot open " << add_scene << "\n";
      return 1;
    }
    std::string text((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
    tetopath::Scene scene;
    if (!scene.parse_from_text(text, &err)) {
      std::cerr << "error: parse: " << err << "\n";
      return 1;
    }
    size_t added = 0, skipped = 0;
    for (const tetopath::LibraryEntry& entry : library.entries) {
      if (tetopath::library_entry_present(scene, entry.id)) {
        ++skipped;
        continue;
      }
      tetopath::LibraryInstance instance;
      if (!tetopath::instantiate_library_entry(&scene, entry, &instance, &err)) {
        std::cerr << "error: " << err << "\n";
        return 1;
      }
      ++added;
    }
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out) {
      std::cerr << "error: cannot write " << output << "\n";
      return 1;
    }
    out << scene.dump_to_text() << "\n";
    std::cout << add_scene << " -> " << output << ": " << added
              << " materials added, " << skipped << " already present\n";
    return 0;
  }

  if (verb == "osl") {
    if (argc < 3) {
      std::cerr
          << "error: osl needs --selftest[=stdlib|context|texture|procedural]\n";
      return 2;
    }
    if (argc != 3) {
      std::cerr << "error: unknown osl option '" << argv[3] << "'\n";
      return 2;
    }
    const std::string mode = argv[2];
    if (mode == "--selftest") {
      tetopath::print_osl_stdlib_selftest(stdout);
      tetopath::print_osl_conformance_all(stdout);
      return 0;
    }
    if (mode == "--selftest=stdlib") {
      tetopath::print_osl_stdlib_selftest(stdout);
      return 0;
    }
    if (mode == "--selftest=context") {
      tetopath::print_osl_conformance_selftest(
          tetopath::OslConformanceArea::kContext, stdout);
      return 0;
    }
    if (mode == "--selftest=texture") {
      tetopath::print_osl_conformance_selftest(
          tetopath::OslConformanceArea::kTexture, stdout);
      return 0;
    }
    if (mode == "--selftest=procedural") {
      tetopath::print_osl_conformance_selftest(
          tetopath::OslConformanceArea::kProcedural, stdout);
      return 0;
    }
    std::cerr << "error: osl needs --selftest[=stdlib|context|texture|"
                 "procedural]\n";
    return 2;
  }

  if (verb == "osl-graph") {
    if (argc < 3) {
      std::cerr << "error: osl-graph needs a .osl path\n";
      return 2;
    }
    const std::string source_path = argv[2];
    std::string output_path;
    for (int i = 3; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "-o") {
        if (i + 1 >= argc) {
          std::cerr << "error: -o needs an output path\n";
          return 2;
        }
        output_path = argv[++i];
      } else {
        std::cerr << "error: unknown osl-graph option '" << arg << "'\n";
        return 2;
      }
    }

    tetopath::Scene scene;
    tetopath::OslSourceGraphInfo info;
    std::string err;
    if (!tetopath::build_osl_source_graph_file(source_path, &scene, &info,
                                               &err)) {
      std::cerr << "error: " << err << "\n";
      return 1;
    }
    std::cout << source_path << ": shader " << info.shader_name << " -> "
              << scene.items.size() << " nodes, " << scene.links.size()
              << " links\n";
    for (const tetopath::Item& item : scene.items) {
      std::cout << "  #" << item.id << " " << item.type << " '" << item.name
                << "'";
      if (const tetopath::Channel* value = item.find("value"))
        if (value->type == tetopath::Channel::kFloat)
          std::cout << " = " << value->f;
      std::cout << "\n";
    }
    for (const tetopath::Link& link : scene.links) {
      const tetopath::Item* from = scene.get(link.from.id);
      const tetopath::Item* to = scene.get(link.to.id);
      std::cout << "  link " << (from ? from->name : "?") << "."
                << link.from.ch << " -> " << (to ? to->name : "?") << "."
                << link.to.ch << "\n";
    }
    if (!output_path.empty()) {
      std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
      if (!out) {
        std::cerr << "error: cannot write " << output_path << "\n";
        return 1;
      }
      out << scene.dump_to_text() << "\n";
      std::cout << source_path << " -> " << output_path << "\n";
    }
    return 0;
  }

  if (verb == "inspect") {
    if (argc < 3) {
      std::cerr << "error: inspect needs a scene path\n";
      return 2;
    }
    const std::string path = argv[2];
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
      std::cerr << "error: cannot open " << path << "\n";
      return 1;
    }
    std::string text;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);

    tetopath::Scene scene;
    std::string err;
    if (!scene.parse_from_text(text, &err)) {
      std::cerr << "error: parse: " << err << "\n";
      return 1;
    }
    std::cout << path << ": " << scene.items.size() << " items, "
              << scene.links.size() << " links\n";
    for (const auto& item : scene.items) {
      std::cout << "  #" << item.id << " " << item.type << " '" << item.name
                << "' (" << item.channels.size() << " channels)";
      const tetopath::Channel* active = item.find("active");
      if (active && active->type == tetopath::Channel::kBool && !active->b)
        std::cout << " [inert]";
      std::cout << "\n";
    }
    for (const auto& link : scene.links) {
      const tetopath::Item* from = scene.get(link.from.id);
      const tetopath::Item* to = scene.get(link.to.id);
      std::cout << "  link " << (from ? from->name : "?") << "."
                << link.from.ch << " -> " << (to ? to->name : "?") << "."
                << link.to.ch << "\n";
    }
    return 0;
  }

  std::cerr << "error: unknown command '" << verb << "'\n";
  usage();
  return 2;
}
