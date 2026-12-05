// tetopath — TV0 volume-contract smoke (docs/design/69 §11): `.tpvol`
// round-trip and malformed-input gates, bounds/field lookup, frame templates,
// scene v3 rules, plan resolution (one volume, required fields, CLI frame),
// and the loud TV1 transport refusal.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include <unistd.h>

#include "tetopath/demo.h"
#include "tetopath/aov.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "tetopath/volume.h"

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

bool contains(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

std::string temp_dir() {
  const char* tmp = std::getenv("TMPDIR");
  const std::string base = tmp && *tmp ? tmp : "/tmp";
  const std::string tmpl = base + "/tetopath_volume_XXXXXX";
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* made = mkdtemp(buf.data());
  ok(made != nullptr, "create the volume smoke temp directory");
  return std::string(made);
}

bool write_bytes(const std::string& path, const std::vector<unsigned char>& data) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const size_t n = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
  const bool good = n == data.size() && std::fflush(f) == 0;
  std::fclose(f);
  return good;
}

std::vector<unsigned char> read_bytes(const std::string& path) {
  std::vector<unsigned char> out;
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return out;
  unsigned char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
    out.insert(out.end(), buf, buf + n);
  std::fclose(f);
  return out;
}

VolumeField field(const std::string& name, int nx, int ny, int nz,
                   double value = 0.25) {
  VolumeField f;
  f.name = name;
  f.sampling = kVolumeSamplingCenter;
  f.origin = Vec3(1, 2, 3);
  f.voxel_size = Vec3(0.5, 0.5, 0.5);
  f.dims[0] = nx;
  f.dims[1] = ny;
  f.dims[2] = nz;
  f.values.assign(f.sample_count(), float(value));
  return f;
}

PlanVolumePayload plume_payload() {
  PlanVolumePayload p;
  p.fields.push_back(field("density", 2, 3, 4, 0.25));
  p.fields.push_back(field("temperature", 2, 3, 4, 0.75));
  p.fields.push_back(field("flame", 2, 3, 4, 0.5));
  VolumeField vel = field("vel.x", 3, 3, 3, -1.0);
  vel.sampling = kVolumeSamplingFaceX;
  p.fields.push_back(vel);
  return p;
}

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}
Channel cint(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}
Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}
Channel cbool(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}
Channel ccolor(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Scene volume_scene(const std::string& payload) {
  Scene s = make_demo_scene();
  s.version = 3;
  Item& v = s.add(100, "Volume", "plume");
  v.channel("payload") = cstr(payload);
  v.channel("frame") = cint(1);
  s.rebuild_index();
  return s;
}

}  // namespace

int main() {
  const std::string dir = temp_dir();
  const std::string path = dir + "/plume.tpvol";

  // ── payload round-trip ───────────────────────────────────────────────────
  PlanVolumePayload written = plume_payload();
  std::string err;
  ok(write_volume_payload(path, written, &err), "write payload: " + err);
  ok(is_volume_payload(path), ".tpvol extension is a volume payload");
  ok(!is_volume_payload(dir + "/plume.tetov"), ".tetov is not a .tpvol");
  PlanVolumePayload read;
  ok(load_volume_payload(path, &read, &err), "read payload: " + err);
  ok(read.fields.size() == 4, "field count survives round-trip");
  ok(read.find_field("density") == 0 && read.find_field("temperature") == 1 &&
         read.find_field("flame") == 2 && read.find_field("vel.x") == 3 &&
         read.find_field("missing") == -1,
     "named field lookup");
  ok(read.field("density")->values.size() == 24 &&
         read.field("density")->values[7] == 0.25f &&
         read.field("temperature")->values[0] == 0.75f,
     "sample values survive round-trip in x-fastest order");
  ok(read.field("vel.x")->sampling == kVolumeSamplingFaceX,
     "MAC sampling survives round-trip");
  ok(std::fabs(read.bounds_min.x - 0.75) < 1e-9 &&
         std::fabs(read.bounds_max.x - 1.75) < 1e-9,
     "payload bounds come from the sample grid");

  Vec3 lo, hi;
  volume_field_bounds(*read.field("vel.x"), &lo, &hi);
  ok(std::fabs(lo.x - 1.0) < 1e-9 && std::fabs(hi.x - 2.0) < 1e-9,
     "MAC axis bounds start at the first face");
  ok(std::fabs(lo.y - 1.75) < 1e-9 && std::fabs(hi.y - 3.25) < 1e-9,
     "non-MAC axes stay center-sampled");

  // ── frame templates ─────────────────────────────────────────────────────
  std::string resolved;
  ok(resolve_volume_frame_path("frames/vol_%04d.tpvol", 7, &resolved, &err) &&
         resolved == "frames/vol_0007.tpvol",
     "%04d template");
  ok(resolve_volume_frame_path("v%d.tpvol", 42, &resolved, &err) &&
         resolved == "v42.tpvol",
     "%d template");
  ok(resolve_volume_frame_path("plain.tpvol", 9, &resolved, &err) &&
         resolved == "plain.tpvol",
     "a path without a template is unchanged");
  ok(resolve_volume_frame_path("100%%_%04d.tpvol", 8, &resolved, &err) &&
         resolved == "100%_0008.tpvol",
     "%% escapes to a literal percent");
  ok(!resolve_volume_frame_path("v%s.tpvol", 1, &resolved, &err) &&
         contains(err, "unsupported frame placeholder"),
     "unknown placeholders are refused");

  // ── malformed payloads ──────────────────────────────────────────────────
  const std::vector<unsigned char> good = read_bytes(path);
  auto mutate = [&](const char* tag, size_t offset,
                    std::vector<unsigned char> bytes) {
    std::vector<unsigned char> bad = good;
    for (size_t i = 0; i < bytes.size() && offset + i < bad.size(); ++i)
      bad[offset + i] = bytes[i];
    const std::string p = dir + "/" + tag + ".tpvol";
    ok(write_bytes(p, bad), std::string("write malformed payload ") + tag);
    PlanVolumePayload ignored;
    ok(!load_volume_payload(p, &ignored, &err),
       std::string(tag) + " is refused");
    return err;
  };
  ok(contains(mutate("bad_magic", 0, {'X'}), "not a TETOPATH-VOL"),
     "bad magic is located");
  ok(contains(mutate("bad_version", 12, {2, 0, 0, 0}), "unsupported volume payload version"),
     "unsupported version is located");
  ok(contains(mutate("zero_fields", 16, {0, 0, 0, 0}), "field count"),
     "empty payload is refused");
  ok(contains(mutate("too_many_fields", 16, {65, 0, 0, 0}), "field count"),
     "field count cap is enforced");
  const size_t name_len = size_t(std::strlen("density"));
  const size_t sampling_offset = 12 + 4 + 4 + 4 + name_len;
  ok(contains(mutate("bad_sampling", sampling_offset, {9}), "sampling"),
     "unknown sampling mode is refused");
  const size_t dims_offset = sampling_offset + 1 + 48;
  ok(contains(mutate("huge_dims", dims_offset, {100, 0, 0, 0}),
              "truncated sample values"),
     "a value count that disagrees with dims is refused");
  {
    std::vector<unsigned char> short_data(good.begin(), good.begin() + 40);
    const std::string p = dir + "/truncated.tpvol";
    ok(write_bytes(p, short_data), "write truncated payload");
    PlanVolumePayload ignored;
    ok(!load_volume_payload(p, &ignored, &err) && contains(err, "truncated"),
       "truncated payload is refused");
    std::vector<unsigned char> extra = good;
    extra.push_back(0);
    ok(write_bytes(p, extra), "write payload with trailing byte");
    ok(!load_volume_payload(p, &ignored, &err) && contains(err, "trailing"),
       "trailing bytes are refused");
  }

  // ── scene v3 rules ──────────────────────────────────────────────────────
  Scene old = volume_scene(path);
  old.version = 1;
  std::string text = old.dump_to_text();
  ok(contains(text, "\"version\": 3"), "writer bumps a scene with a Volume to v3");
  Scene parsed;
  ok(parsed.parse_from_text(text, &err), "v3 scene parses: " + err);
  ok(parsed.version == 3 && parsed.find_first("Volume") != nullptr,
     "v3 volume item round-trips");
  {
    Scene v2 = old;
    v2.version = 2;
    std::string raw = v2.dump_to_text();
    // Simulate a v2 document that illegally contains a Volume item.
    size_t at = raw.find("\"version\": 3");
    ok(at != std::string::npos, "v2 scene with a Volume still writes v3");
    raw.replace(at, std::string("\"version\": 3").size(), "\"version\": 2");
    Scene bad;
    ok(!bad.parse_from_text(raw, &err) && contains(err, "version-3 feature"),
       "v2 document with a Volume is rejected");
    raw.replace(raw.find("\"version\": 2"), std::string("\"version\": 2").size(),
                "\"version\": 1");
    ok(!bad.parse_from_text(raw, &err) && contains(err, "version-3 feature"),
       "v1 document with a Volume is rejected");
  }
  {
    Scene future = volume_scene(path);
    future.version = 4;
    Scene bad;
    ok(!bad.parse_from_text(future.dump_to_text(), &err) &&
           contains(err, "newer than this reader"),
       "newer scene versions are refused");
  }
  {
    Scene flat = make_demo_scene();
    ok(contains(flat.dump_to_text(), "\"version\": 1"),
       "a scene without a Volume still writes v1");
  }

  // ── plan resolution ─────────────────────────────────────────────────────
  const std::string templated = dir + "/vol_%04d.tpvol";
  ok(write_volume_payload(templated, written, &err), "write template payload");
  // The template itself exists, but plan resolution reads the frame-resolved
  // path; materialize the frames used by the checks below.
  for (int frame : {1, 3, 7}) {
    std::string resolved;
    ok(resolve_volume_frame_path(templated, frame, &resolved, &err),
       "resolve fixture frame " + std::to_string(frame));
    ok(write_volume_payload(resolved, written, &err),
       "write fixture frame " + std::to_string(frame));
  }
  Scene scene = volume_scene(templated);
  EnginePlan plan;
  build_engine_plan(scene, "", &plan, &err, nullptr, 7);
  ok(plan.error.empty(), "volume plan builds: " + plan.error);
  ok(plan.volumes.size() == 1 && plan.volume_payloads.size() == 1,
     "one volume and one payload in the plan");
  const PlanVolume& v = plan.volumes.front();
  ok(v.frame == 7 && v.payload == 0 && v.payload_source.find("vol_0007.tpvol") !=
                                           std::string::npos,
     "--frame-index resolves the payload template");
  ok(v.density_field == 0 && v.temperature_field == 1 && v.flame_field == 2,
     "field roles bind by name");
  ok(v.extinction == 1.0 && v.scattering_albedo == 0.0 && v.flame_gate &&
         v.max_steps == 1024 && v.shadow_steps == 64,
     "transfer defaults land in the plan");
  ok(std::fabs(plan.volume_payloads.front().bounds_max.x - 1.75) < 1e-9,
     "plan payload carries sample-grid bounds");

  EnginePlan defaulted;
  build_engine_plan(scene, "", &defaulted, &err, nullptr, -1);
  ok(defaulted.volumes.size() == 1 && defaulted.volumes.front().frame == 1 &&
         contains(defaulted.volumes.front().payload_source, "vol_0001.tpvol"),
     "an unset --frame-index uses Volume.frame");

  scene.find_first("Volume")->channel("frame") = cint(3);
  EnginePlan framed;
  build_engine_plan(scene, "", &framed, &err);
  ok(framed.volumes.size() == 1 && framed.volumes.front().frame == 3,
     "the scene's own frame channel is the default");

  {
    Scene relative = volume_scene("vol_%04d.tpvol");
    EnginePlan p;
    build_engine_plan(relative, dir + "/", &p, &err, nullptr, 7);
    ok(p.volumes.size() == 1 && contains(p.volumes.front().payload_source,
                                          "vol_0007.tpvol"),
       "payload paths resolve against base_dir");
  }
  {
    Scene two = volume_scene(templated);
    two.add(101, "Volume", "second").channel("payload") = cstr(templated);
    two.rebuild_index();
    EnginePlan p;
    build_engine_plan(two, "", &p, &err, nullptr, 1);
    ok(contains(p.error, "more than one Volume"), "two volumes are a plan error");
  }
  {
    PlanVolumePayload thin;
    thin.fields.push_back(plume_payload().fields.front());
    const std::string p = dir + "/thin.tpvol";
    ok(write_volume_payload(p, thin, &err), "write thin payload");
    Scene s = volume_scene(p);
    EnginePlan plan_out;
    build_engine_plan(s, "", &plan_out, &err);
    ok(contains(plan_out.error, "no field 'temperature'"),
       "a missing required field is a plan error");
  }
  {
    Scene s = volume_scene(dir + "/absent_%04d.tpvol");
    EnginePlan plan_out;
    build_engine_plan(s, "", &plan_out, &err);
    ok(contains(plan_out.error, "cannot open"), "a missing payload is refused");
  }
  {
    Scene s = volume_scene(templated);
    s.find_first("Volume")->channel("payload") =
        cstr(dir + "/vol_%s.tpvol");
    EnginePlan plan_out;
    build_engine_plan(s, "", &plan_out, &err);
    ok(contains(plan_out.error, "unsupported frame placeholder"),
       "a bad payload template is a located plan error");
  }
  {
    Scene s = volume_scene(templated);
    s.find_first("Volume")->channel("scatteringAlbedo") = cflt(1.5);
    EnginePlan plan_out;
    build_engine_plan(s, "", &plan_out, &err);
    ok(contains(plan_out.error, "scatteringAlbedo"),
       "out-of-range scattering albedo is refused");
    s.find_first("Volume")->channel("scatteringAlbedo") = cflt(0.0);
    s.find_first("Volume")->channel("singleScatterFactor") = cflt(1.5);
    EnginePlan factor;
    build_engine_plan(s, "", &factor, &err);
    ok(contains(factor.error, "singleScatterFactor"),
       "out-of-range singleScatterFactor is refused");
    s.find_first("Volume")->channel("singleScatterFactor") = cflt(1.0);
    s.find_first("Volume")->channel("emissionMode") = cstr("ramp");
    EnginePlan ramp;
    build_engine_plan(s, "", &ramp, &err);
    ok(contains(ramp.error, "reserved"), "reserved emission modes are refused");
  }
  {
    PlanVolumePayload mac = plume_payload();
    mac.fields[2].sampling = kVolumeSamplingFaceY;
    const std::string p = dir + "/mac_flame.tpvol";
    ok(write_volume_payload(p, mac, &err), "write MAC-flame payload");
    Scene s = volume_scene(p);
    EnginePlan plan_out;
    build_engine_plan(s, "", &plan_out, &err);
    ok(contains(plan_out.error, "center sampling"),
       "a required MAC field is refused");
  }
  {
    Scene only;
    only.version = 3;
    only.add(1, "KernelSettings", "kernelSettings");
    only.add(2, "Volume", "plume").channel("payload") = cstr(templated);
    only.rebuild_index();
    EnginePlan plan_out;
    build_engine_plan(only, "", &plan_out, &err);
    ok(plan_out.error.empty() && plan_out.volumes.size() == 1,
       "a volume-only scene is a valid plan in TV0");
  }
  {
    Scene flat = make_demo_scene();
    EnginePlan plan_out;
    build_engine_plan(flat, "", &plan_out, &err);
    ok(plan_out.error.empty() && plan_out.volumes.empty() &&
           plan_out.volume_payloads.empty(),
       "surface-only plans are unchanged");
  }

  // ── TV1 sampling helpers (the exactness gates MSL mirrors) ────────────────
  {
    VolumeField f = field("density", 2, 2, 2, 1.0);
    f.origin = Vec3(0, 0, 0);
    f.voxel_size = Vec3(1, 1, 1);
    ok(std::fabs(volume_sample(f, Vec3(0, 0, 0)) - 1.0f) < 1e-6,
       "center sample at the grid origin");
    ok(volume_sample(f, Vec3(1.5, 0.5, 0.5)) == 0.0f,
       "a point outside the lattice is empty (never wrapped)");
    VolumeField ramp = field("ramp", 2, 1, 1, 0.0);
    ramp.origin = Vec3(0, 0, 0);
    ramp.voxel_size = Vec3(1, 1, 1);
    ramp.values[0] = 0.0f;
    ramp.values[1] = 1.0f;
    ok(std::fabs(volume_sample(ramp, Vec3(0.5, 0, 0)) - 0.5f) < 1e-6,
       "trilinear midpoint");
    ok(std::fabs(volume_sample(ramp, Vec3(1, 0, 0)) - 1.0f) < 1e-6,
       "the last sample is exact, not wrapped");
  }
  {
    double a = 0.0, b = 0.0;
    ok(volume_ray_box(Vec3(0, 0, 3), Vec3(0, 0, -1), Vec3(-1, -1, -1),
                      Vec3(1, 1, 1), &a, &b) &&
           std::fabs(a - 2.0) < 1e-9 && std::fabs(b - 4.0) < 1e-9,
       "ray/AABB slab clip");
    ok(!volume_ray_box(Vec3(0, 0, 3), Vec3(0, 0, 1), Vec3(-1, -1, -1),
                       Vec3(1, 1, 1), &a, &b),
       "a box behind the ray is a miss");
    ok(!volume_ray_box(Vec3(2, 0, 0), Vec3(0, 0, -1), Vec3(-1, -1, -1),
                       Vec3(1, 1, 1), &a, &b),
       "a ray parallel outside a slab is a miss");
  }
  {
    const Vec3 white = volume_planckian_rgb(6500.0);
    ok(std::fabs(white.x - 1.0) < 0.02 && std::fabs(white.y - 1.0) < 0.02 &&
           std::fabs(white.z - 1.0) < 0.02,
       "Planckian RGB is neutral at 6500 K");
  }

  // ── TV1 analytic gates ────────────────────────────────────────────────────
  // A 3x3x3 unit-voxel grid with samples at -1, 0, 1 has bounds [-1.5, 1.5]
  // and a nonzero lattice spanning exactly two world units; the half-voxel
  // margins sample as empty. A camera at z=3 looking down -Z therefore sees
  // L = 2 of constant medium.
  auto constant_payload = [&](const std::string& p, double density,
                              double temperature, double flame) {
    PlanVolumePayload pay;
    VolumeField den = field("density", 3, 3, 3, float(density));
    den.origin = Vec3(-1, -1, -1);
    den.voxel_size = Vec3(1, 1, 1);
    pay.fields.push_back(den);
    VolumeField temp = den;
    temp.name = "temperature";
    temp.values.assign(temp.sample_count(), float(temperature));
    pay.fields.push_back(temp);
    VolumeField fl = den;
    fl.name = "flame";
    fl.values.assign(fl.sample_count(), float(flame));
    pay.fields.push_back(fl);
    std::string e;
    ok(write_volume_payload(p, pay, &e), "write analytic payload: " + e);
  };
  auto analytic_render = [&](const std::string& p, double bg, double extinction,
                             double emission_scale, int spp, unsigned aov_mask,
                             bool look_away, AovBuffers* aovs,
                             RenderStats* st) {
    Scene s;
    s.version = 3;
    Item& k = s.add(1, "KernelSettings", "kernelSettings");
    k.channel("resolution") = cstr("4x4");
    k.channel("maxDepth") = cint(1);
    Item& sky = s.add(2, "SkyLight", "sky");
    sky.channel("backgroundVisible") = cbool(false);
    sky.channel("backgroundColor") = ccolor({bg, bg, bg});
    sky.channel("intensity") = cflt(1.0);
    Item& v = s.add(3, "Volume", "plume");
    v.channel("payload") = cstr(p);
    v.channel("extinction") = cflt(extinction);
    v.channel("emissionScale") = cflt(emission_scale);
    v.channel("stepSizeVoxels") = cflt(0.05);
    s.rebuild_index();
    RenderOptions opt;
    opt.spp = spp;
    opt.resolution_over = "4x4";
    opt.aov_mask = aov_mask;
    opt.camera_override.enabled = true;
    opt.camera_override.position = Vec3(0, 0, 3);
    opt.camera_override.target = look_away ? Vec3(0, 0, 10) : Vec3(0, 0, 0);
    opt.camera_override.up = Vec3(0, 1, 0);
    opt.camera_override.ortho = true;
    opt.camera_override.ortho_width = 1.0;
    std::vector<float> rgb;
    std::string e;
    ok(render_core(s, opt, &rgb, st, &e, aovs), "analytic render: " + e);
    ok(rgb.size() == 4 * 4 * 3, "analytic render output extent");
    return rgb;
  };

  const std::string slab = dir + "/slab.tpvol";
  constant_payload(slab, 1.0, 0.0, 0.0);
  const double expected_T = std::exp(-1.0);  // sigma_t 0.5 x length 2
  {
    RenderStats st;
    const std::vector<float> px =
        analytic_render(slab, 1.0, 0.5, 1.0, 1, 0, false, nullptr, &st);
    ok(std::fabs(px[0] - expected_T) < 1e-4,
       "absorption slab equals env*exp(-sigma_t*L)");
    ok(std::fabs(px[1] - expected_T) < 1e-4 &&
           std::fabs(px[2] - expected_T) < 1e-4,
       "absorption is neutral across channels");
    ok(st.volume_steps > 0 && st.volume_fields == 3 &&
           st.volume_bytes == 3 * 27 * 4 && st.frame_index == 1,
       "volume stats are reported");
  }
  {
    // The integral telescopes for any jitter/step count, so a constant grid
    // must converge immediately rather than drift with the sample budget.
    for (int spp : {1, 2, 4}) {
      RenderStats st;
      const std::vector<float> px =
          analytic_render(slab, 1.0, 0.5, 1.0, spp, 0, false, nullptr, &st);
      ok(std::fabs(px[0] - expected_T) < 1e-4,
         "constant-grid convergence at spp=" + std::to_string(spp));
    }
  }
  {
    const std::string emit = dir + "/emit.tpvol";
    constant_payload(emit, 0.0, 1.0, 1.0);
    RenderStats st;
    const std::vector<float> px =
        analytic_render(emit, 0.0, 1.0, 2.0, 1, 0, false, nullptr, &st);
    const Vec3 expected = volume_planckian_rgb(3000.0) * 4.0;  // scale 2 x L 2
    ok(std::fabs(px[0] - expected.x) < 1e-4 &&
           std::fabs(px[1] - expected.y) < 1e-4 &&
           std::fabs(px[2] - expected.z) < 1e-4,
       "emission slab equals the analytic line integral");
  }
  {
    AovBuffers aov;
    RenderStats st;
    analytic_render(slab, 1.0, 0.5, 1.0, 1,
                    kAovBitVolumeDepth | kAovBitDensity, false, &aov, &st);
    ok(std::fabs(aov.density[0] - 1.0) < 1e-4,
       "density AOV is the integrated optical depth");
    ok(aov.volume_depth[0] > 3.3 && aov.volume_depth[0] < 3.5,
       "volumeDepth AOV is the camera distance at T=0.5");
  }
  {
    AovBuffers aov;
    RenderStats st;
    const std::vector<float> px =
        analytic_render(slab, 1.0, 0.5, 1.0, 1,
                        kAovBitVolumeDepth | kAovBitDensity, true, &aov, &st);
    ok(aov.density[0] == 0.0f && aov.volume_depth[0] == 0.0f,
       "volume AOVs are zero when the ray misses the box");
    ok(std::fabs(px[0] - 1.0) < 1e-5,
       "a missed volume leaves the background untouched");
    ok(st.volume_steps == 0, "a missed volume marches zero steps");
  }
  {
    Scene flat = make_demo_scene();
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "4x4";
    opt.aov_mask = kAovBitVolumeDepth | kAovBitDensity;
    AovBuffers aov;
    std::vector<float> rgb;
    std::string e;
    ok(render_core(flat, opt, &rgb, nullptr, &e, &aov),
       "a surface-only scene accepts volume AOV requests: " + e);
    ok(aov.density[0] == 0.0f && aov.volume_depth[0] == 0.0f,
       "volume AOV background is zero with no Volume item");
  }
  {
    Scene scatter = scene;
    scatter.find_first("Volume")->channel("scatteringAlbedo") = cflt(0.5);
    RenderOptions opt;
    opt.aov_mask = kAovBitTemperature | kAovBitFlame;
    std::vector<float> rgb;
    std::string e;
    AovBuffers scatter_aov;
    ok(render_core(scatter, opt, &rgb, nullptr, &e, &scatter_aov),
       "TV3 accepts one-scatter: " + e);
    ok(!rgb.empty(), "TV3 produces an image with scattering enabled");
    ok(!scatter_aov.temperature.empty() && !scatter_aov.flame.empty(),
       "TV3 temperature/flame AOVs are allocated");
  }

  std::filesystem::remove_all(dir);
  std::printf("volume_smoke: PASS (%d checks)\n", checks);
  return 0;
}
