// tetopath — bottom action-bar catalog gate (docs/design/24-bottom-action-bar.md §6).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

#include "tetopath/actionbar.h"
#include "tetopath/live.h"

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
}  // namespace

int main() {
  const std::vector<BarItem>& items = action_bar();
  ok(items.size() == 6, "exactly six buttons");
  ok(items[0].action == BarAction::kBeauty, "Beauty is first");
  ok(items[1].action == BarAction::kKernel, "Kernel is second");
  ok(items[2].action == BarAction::kCamera, "Camera is third");
  ok(items[3].action == BarAction::kPasses, "Passes is fourth");
  ok(items[4].action == BarAction::kMaterials, "Materials is fifth");
  ok(items[5].action == BarAction::kLog, "Log is sixth");

  std::set<std::string> ids;
  for (const BarItem& item : items) {
    ok(item.id && *item.id, "id is non-empty");
    ok(item.label && *item.label, "label is non-empty");
    ok(item.tooltip && *item.tooltip, "tooltip is non-empty");
    ok(std::strlen(item.label) <= 10, "label fits the 30 pt strip");
    ok(ids.insert(item.id).second, "id is unique");
    ok(item.enabled != nullptr, "enablement is defined");
  }

  ok(find_bar_item("camera") == &items[2], "camera id resolves");
  ok(find_bar_item("missing") == nullptr, "unknown id returns null");
  ok(find_bar_item("environment") == nullptr,
     "reserved Environment row stays absent");

  BarContext empty;
  ok(bar_enabled(BarAction::kBeauty, empty), "Beauty is live without a scene");
  ok(bar_enabled(BarAction::kLog, empty), "Log is live without a scene");
  ok(bar_enabled(BarAction::kMaterials, empty),
     "Materials is live without a scene");
  ok(!bar_enabled(BarAction::kKernel, empty), "Kernel dims without an item");
  ok(!bar_enabled(BarAction::kCamera, empty), "Camera dims without an item");
  ok(!bar_enabled(BarAction::kPasses, empty), "Passes dims without an item");

  BarContext full;
  full.has_kernel_item = true;
  full.has_render = true;
  full.pass_count = 3;
  for (const BarItem& item : items) ok(item.enabled(full), "all live with an item");

  // Resolving the catalog is a pure model read; it must not touch the document.
  Scene s;
  s.add(1, "KernelSettings", "k");
  const uint64_t before = fingerprint_scene(s).hash;
  (void)action_bar();
  ok(find_bar_item("kernel") != nullptr, "lookup succeeds");
  ok(fingerprint_scene(s).hash == before, "catalog does not write the scene");
  ok(action_bar().size() == 6, "repeated calls keep the fixed order");

  std::printf("actionbar_smoke: PASS (%d checks)\n", checks);
  return 0;
}
