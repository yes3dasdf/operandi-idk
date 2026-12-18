// tetopath — Phase 5c kernel-settings form gate: catalog shape, documented
// defaults, bound/unbound behavior, clamping, typed storage, enum
// canonicalization, link refusal, reset, fingerprint integration, and
// plan/post acceptance for every value the form can produce.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/live.h"
#include "tetopath/plan.h"
#include "tetopath/post.h"
#include "tetopath/settings.h"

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

bool near(double a, double b) { return std::fabs(a - b) < 1e-12; }

const Channel& stored(const Scene& scene, const char* channel) {
  const Item* kernel = scene.find_first("KernelSettings");
  const Channel* c = kernel ? kernel->find(channel) : nullptr;
  if (!c) {
    std::printf("FAIL: channel '%s' is absent\n", channel);
    std::exit(1);
  }
  return *c;
}

bool plan_and_post_ok(const Scene& scene, const char* what) {
  EnginePlan plan;
  std::string err;
  build_engine_plan(scene, "", &plan, &err);
  if (!plan.error.empty()) {
    std::printf("plan failed (%s): %s\n", what, plan.error.c_str());
    return false;
  }
  PostSettings post;
  std::string post_err;
  if (!build_post_settings(scene, &post, &post_err)) {
    std::printf("post failed (%s): %s\n", what, post_err.c_str());
    return false;
  }
  return true;
}

Channel tex_constant(double value) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = value;
  return c;
}

}  // namespace

int main() {
  // 1 — catalog shape.
  const std::vector<KnobDef>& defs = kernel_knob_defs();
  ok(defs.size() == 24, "catalog has twenty-four realized knobs");
  ok(find_knob("spp") != nullptr, "find_knob resolves a known channel");
  ok(find_knob("not-a-knob") == nullptr, "find_knob rejects an unknown channel");

  std::set<std::string> channels;
  std::set<std::string> sections;
  for (const KnobDef& def : defs) {
    ok(channels.insert(def.channel).second, "channels are unique");
    ok(!def.label.empty(), "every knob has a label");
    ok(!def.section.empty(), "every knob has a section");
    sections.insert(def.section);
    if (def.kind == KnobKind::kEnum) {
      ok(!def.options.empty(), "every enum offers at least one option");
      ok(knob_option_index(def, def.default_value.s) == 0,
         "the documented default is the first enum option");
    } else {
      const double value = def.kind == KnobKind::kInt
                               ? double(def.default_value.i)
                               : def.default_value.f;
      ok(def.min <= value && value <= def.max,
         "the documented default is inside the form range");
      ok(def.step > 0.0, "numeric knobs have a positive step");
    }
  }
  ok(sections.size() == 6, "catalog groups into six sections");
  ok(sections.count("Transport") && sections.count("Sampling") &&
         sections.count("GI") && sections.count("Film") &&
         sections.count("Neural") && sections.count("Lighting"),
     "section names are the documented ones");

  // 2 — documented defaults on a fresh demo document.
  Scene scene = make_demo_scene();
  KernelForm form(&scene);
  ok(form.bound(), "demo scene binds to its KernelSettings item");
  ok(form.item() != nullptr, "bound form exposes the item");

  Channel v;
  ok(form.read("spp", &v) && v.type == Channel::kInt && v.i == 0,
     "spp defaults to the CLI/default budget");
  ok(form.read("maxDepth", &v) && v.i == 2, "maxDepth defaults to 2");
  ok(form.read("maxDiffuseDepth", &v) && v.i == -1,
     "maxDiffuseDepth inherits maxDepth by default");
  ok(form.read("maxGlossyDepth", &v) && v.i == -1,
     "maxGlossyDepth inherits maxDepth by default");
  ok(form.read("maxSpecularDepth", &v) && v.i == -1,
     "maxSpecularDepth inherits maxDepth by default");
  ok(form.read("pathTerminationPower", &v) && near(v.f, 0.0),
     "pathTerminationPower is off by default");
  ok(form.read("adaptive", &v) && v.b, "demo's adaptive channel reads back");
  ok(form.read("adaptiveStrength", &v) && v.type == Channel::kPercent &&
         near(v.f, 0.33),
     "adaptiveStrength reads as a percent");
  ok(form.read("adaptiveMinSamples", &v) && v.i == 16,
     "adaptiveMinSamples reads 16");
  ok(form.read("giClamp", &v) && v.b, "demo's giClamp reads back");
  ok(form.read("giClampValue", &v) && near(v.f, 1.0),
     "absent giClampValue reads its default");
  ok(form.read("clampFirefly", &v) && near(v.f, 0.0),
     "absent clampFirefly reads off");
  ok(form.read("rayConeFiltering", &v) && !v.b,
     "absent rayConeFiltering reads false");
  ok(form.read("nrc.enabled", &v) && !v.b,
     "absent nrc.enabled reads off");
  ok(form.read("nrc.warmup_spp", &v) && v.i == 64,
     "absent nrc.warmup_spp reads 64");
  ok(form.read("nrc.online_training", &v) && !v.b,
     "absent nrc.online_training reads off");
  ok(form.read("exposure", &v) && near(v.f, 1.0),
     "absent exposure reads its default");
  ok(form.read("display", &v) && v.s == "sRGB",
     "absent display reads its default");
  ok(form.read("dither", &v) && !v.b, "absent dither reads false");
  ok(form.read("ditherStrength", &v) && near(v.f, 1.0),
     "absent ditherStrength reads 1.0");
  ok(form.read("mode", &v) && v.s == "PathTracer",
     "mode shows the stored spelling");

  // 3 — unbound and unknown behavior.
  Scene bare;
  KernelForm unbound(&bare);
  ok(!unbound.bound(), "a scene without KernelSettings does not bind");
  ok(unbound.write_number("spp", 4) == KnobEdit::kNoScene,
     "unbound writes report kNoScene");
  ok(!unbound.read("spp", &v), "unbound reads fail");
  ok(form.write_number("not-a-knob", 1) == KnobEdit::kUnknownChannel,
     "unknown writes are rejected");
  ok(!form.read("not-a-knob", &v), "unknown reads are rejected");
  ok(form.write_string("mode", "PathTracing") == KnobEdit::kReadOnly,
     "mode is read-only");
  ok(form.reset("mode") == KnobEdit::kReadOnly, "mode has no reset path");

  // 4 — clamping at both ends and typed storage.
  Channel out;
  ok(form.write_number("spp", -5.0, &out) == KnobEdit::kOk &&
         out.type == Channel::kInt && out.i == 0,
     "negative spp clamps to 0");
  ok(form.write_number("spp", 2500000.0, &out) == KnobEdit::kOk &&
         out.i == 1000000,
     "oversized spp clamps to the cap");
  ok(form.write_number("maxDepth", 0.0, &out) == KnobEdit::kOk && out.i == 1,
     "maxDepth clamps up to 1");
  ok(form.write_number("maxDepth", 99.0, &out) == KnobEdit::kOk && out.i == 8,
     "maxDepth clamps down to 8");
  ok(form.write_number("maxDepth", 7.6, &out) == KnobEdit::kOk && out.i == 8,
     "integer knobs round to the nearest int");
  ok(form.write_number("maxDiffuseDepth", -9.0, &out) == KnobEdit::kOk &&
         out.i == -1,
     "maxDiffuseDepth clamps up to -1");
  ok(form.write_number("maxSpecularDepth", 99.0, &out) == KnobEdit::kOk &&
         out.i == 8,
     "maxSpecularDepth clamps down to maxDepth's ceiling");
  ok(form.write_number("pathTerminationPower", 9.0, &out) == KnobEdit::kOk &&
         near(out.f, 4.0),
     "pathTerminationPower clamps to its ceiling");
  ok(form.write_number("adaptiveStrength", 0.0, &out) == KnobEdit::kOk &&
         out.type == Channel::kPercent && near(out.f, 0.02),
     "adaptiveStrength clamps to its floor and stores a percent");
  ok(form.write_number("adaptiveStrength", 9.0, &out) == KnobEdit::kOk &&
         near(out.f, 1.0),
     "adaptiveStrength clamps to 1");
  ok(form.write_number("giClampValue", -3.0, &out) == KnobEdit::kOk &&
         near(out.f, 0.01),
     "giClampValue clamps to a positive value");
  ok(form.write_number("clampFirefly", -3.0, &out) == KnobEdit::kOk &&
         near(out.f, 0.0),
     "clampFirefly clamps to off");
  ok(form.write_number("clampFirefly", 5000.0, &out) == KnobEdit::kOk &&
         near(out.f, 1000.0),
     "clampFirefly clamps to its ceiling");
  ok(form.write_number("exposure", -1.0, &out) == KnobEdit::kOk &&
         near(out.f, 0.05),
     "exposure clamps to the form floor");
  ok(form.write_number("exposure", 1000.0, &out) == KnobEdit::kOk &&
         near(out.f, 20.0),
     "exposure clamps to the form ceiling");
  ok(form.write_number("ditherStrength", 2.0, &out) == KnobEdit::kOk &&
         near(out.f, 1.0),
     "ditherStrength clamps to 1");
  ok(form.write_number("adaptiveStrength", std::nan("")) ==
         KnobEdit::kOutOfRange,
     "a non-finite number is refused, not clamped");
  ok(stored(scene, "spp").type == Channel::kInt, "spp stores as an int");
  ok(stored(scene, "adaptiveStrength").type == Channel::kPercent,
     "adaptiveStrength stores as a percent");
  ok(stored(scene, "exposure").type == Channel::kFloat,
     "exposure stores as a float");

  // 5 — booleans and enum canonicalization.
  ok(form.write_bool("adaptive", false, &out) == KnobEdit::kOk && !out.b,
     "bool writes store their value");
  ok(form.write_bool("giClamp", false) == KnobEdit::kOk &&
         !stored(scene, "giClamp").b,
     "bool writes reach the document");
  ok(form.write_string("display", "aces", &out) == KnobEdit::kOk &&
         out.s == "ACES",
     "display writes canonicalize ignoring case");
  ok(stored(scene, "display").s == "ACES",
     "the canonical spelling is stored");
  ok(form.read("display", &v) && v.s == "ACES",
     "the canonical spelling reads back");
  ok(form.write_string("display", "bogus") == KnobEdit::kOutOfRange,
     "unknown enum spellings are refused");
  ok(stored(scene, "display").s == "ACES",
     "a refused enum write leaves the document untouched");
  ok(knob_option_index(*find_knob("display"), " linear ") == 2,
     "enum matching ignores case and surrounding space");

  // 6 — linked channels read through the graph but are never written.
  Scene linked_scene = make_demo_scene();
  Item& tex = linked_scene.add(100, "TexConstant", "exposureTex");
  tex.channel("value") = tex_constant(4.0);
  Link link;
  link.from = {100, "output"};
  link.to = {1, "exposure"};
  linked_scene.links.push_back(link);
  linked_scene.rebuild_index();
  KernelForm linked_form(&linked_scene);
  ok(linked_form.linked("exposure"), "an incoming link is reported");
  ok(!linked_form.linked("spp"), "unlinked channels report false");
  ok(linked_form.read("exposure", &v) && near(v.f, 4.0),
     "reads follow linked-wins evaluation");
  ok(linked_form.write_number("exposure", 2.0) == KnobEdit::kLinked,
     "writes to a linked channel are refused");
  ok(linked_form.reset("exposure") == KnobEdit::kLinked,
     "reset refuses a linked channel");
  ok(linked_form.reset_all() == 22,
     "reset_all skips mode and the linked channel");

  // 7 — reset restores the documented defaults.
  Scene reset_scene = make_demo_scene();
  KernelForm reset_form(&reset_scene);
  reset_form.write_number("spp", 64);
  reset_form.write_number("maxDepth", 6);
  reset_form.write_number("maxDiffuseDepth", 3);
  reset_form.write_number("maxGlossyDepth", 2);
  reset_form.write_number("maxSpecularDepth", 1);
  reset_form.write_number("pathTerminationPower", 1.5);
  reset_form.write_number("adaptiveStrength", 0.8);
  reset_form.write_number("adaptiveMinSamples", 40);
  reset_form.write_number("giClampValue", 3.0);
  reset_form.write_number("clampFirefly", 2.5);
  reset_form.write_number("exposure", 2.5);
  reset_form.write_string("display", "ACES");
  reset_form.write_bool("dither", true);
  reset_form.write_number("ditherStrength", 0.5);
  ok(reset_form.reset("spp") == KnobEdit::kOk, "single reset succeeds");
  ok(reset_form.read("spp", &v) && v.i == 0, "single reset restores 0");
  ok(reset_form.reset_all() == 23, "reset_all writes every writable knob");
  ok(reset_form.read("maxDepth", &v) && v.i == 2, "reset restores maxDepth");
  ok(reset_form.read("maxDiffuseDepth", &v) && v.i == -1,
     "reset restores maxDiffuseDepth");
  ok(reset_form.read("maxGlossyDepth", &v) && v.i == -1,
     "reset restores maxGlossyDepth");
  ok(reset_form.read("maxSpecularDepth", &v) && v.i == -1,
     "reset restores maxSpecularDepth");
  ok(reset_form.read("pathTerminationPower", &v) && near(v.f, 0.0),
     "reset restores pathTerminationPower off");
  ok(reset_form.read("adaptive", &v) && !v.b, "reset restores adaptive off");
  ok(reset_form.read("adaptiveStrength", &v) && near(v.f, 0.33),
     "reset restores adaptiveStrength");
  ok(reset_form.read("adaptiveMinSamples", &v) && v.i == 16,
     "reset restores adaptiveMinSamples");
  ok(reset_form.read("giClamp", &v) && !v.b, "reset restores giClamp off");
  ok(reset_form.read("giClampValue", &v) && near(v.f, 1.0),
     "reset restores giClampValue");
  ok(reset_form.read("clampFirefly", &v) && near(v.f, 0.0),
     "reset restores clampFirefly off");
  ok(reset_form.read("exposure", &v) && near(v.f, 1.0),
     "reset restores exposure");
  ok(reset_form.read("display", &v) && v.s == "sRGB", "reset restores display");
  ok(reset_form.read("dither", &v) && !v.b, "reset restores dither off");
  ok(reset_form.read("ditherStrength", &v) && near(v.f, 1.0),
     "reset restores ditherStrength");
  ok(reset_form.read("rayConeFiltering", &v) && !v.b,
     "reset restores rayConeFiltering off");
  ok(reset_form.read("nrc.enabled", &v) && !v.b,
     "reset restores the neural radiance cache off");
  ok(reset_form.read("nrc.warmup_spp", &v) && v.i == 64,
     "reset restores the NRC warm-up budget");
  ok(reset_form.read("nrc.online_training", &v) && !v.b,
     "reset restores NRC online training off");
  ok(reset_form.read("mode", &v) && v.s == "PathTracer",
     "reset_all leaves the read-only mode alone");

  // 8 — a write is a live-pass change; an identical write is not.
  Scene live_scene = make_demo_scene();
  KernelForm live_form(&live_scene);
  const uint64_t before = fingerprint_scene(live_scene).hash;
  ok(live_form.write_number("exposure", 1.5) == KnobEdit::kOk,
     "exposure write succeeds for the live pass");
  const uint64_t after = fingerprint_scene(live_scene).hash;
  ok(after != before, "a form write changes the scene fingerprint");
  ok(live_form.write_number("exposure", 1.5) == KnobEdit::kOk,
     "an identical write is accepted");
  ok(fingerprint_scene(live_scene).hash == after,
     "an identical write does not change the fingerprint");

  // 9 — every value the form can produce is accepted by plan + post.
  Scene plan_scene = make_demo_scene();
  KernelForm plan_form(&plan_scene);
  for (const KnobDef& def : defs) {
    if (def.kind == KnobKind::kEnum || def.read_only) continue;
    ok(plan_form.write_number(def.channel, def.min) == KnobEdit::kOk,
       "numeric minimum is writable");
  }
  ok(plan_and_post_ok(plan_scene, "all numeric knobs at their minimum"),
     "the plan and post accept every form minimum");
  for (const KnobDef& def : defs) {
    if (def.kind == KnobKind::kEnum || def.read_only) continue;
    ok(plan_form.write_number(def.channel, def.max) == KnobEdit::kOk,
       "numeric maximum is writable");
  }
  ok(plan_and_post_ok(plan_scene, "all numeric knobs at their maximum"),
     "the plan and post accept every form maximum");
  for (const std::string& option : find_knob("display")->options) {
    ok(plan_form.write_string("display", option) == KnobEdit::kOk,
       "every display option is writable");
    ok(plan_and_post_ok(plan_scene, "display option"), 
       "the plan and post accept every display option");
    PostSettings post;
    std::string err;
    ok(build_post_settings(plan_scene, &post, &err) && post.display == option,
       "the stored display option reaches the post stack");
  }

  std::printf("settings_smoke: %d checks\n", checks);
  return 0;
}
