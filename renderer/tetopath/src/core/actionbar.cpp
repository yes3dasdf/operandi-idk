// tetopath — bottom action-bar catalog. See docs/design/24-bottom-action-bar.md.
#include "tetopath/actionbar.h"

namespace tetopath {

namespace {

bool always(const BarContext&) { return true; }
bool has_kernel(const BarContext& c) { return c.has_kernel_item; }

}  // namespace

const std::vector<BarItem>& action_bar() {
  static const std::vector<BarItem> items = {
      {BarAction::kBeauty, "beauty", "Beauty",
       "Show the beauty buffer and clear section focus.", always},
      {BarAction::kKernel, "kernel", "Kernel",
       "Reveal kernel settings (transport, sampling, GI).", has_kernel},
      {BarAction::kCamera, "camera", "Camera",
       "Open the render-camera controls.", has_kernel},
      {BarAction::kPasses, "passes", "Passes",
       "Reveal output passes; AOV display arrives in P2.", has_kernel},
      {BarAction::kMaterials, "materials", "Materials",
       "Browse the material library as thumbnails.", always},
      {BarAction::kLog, "log", "Log",
       "Show the latest render status detail.", always},
  };
  return items;
}

const BarItem* find_bar_item(std::string_view id) {
  for (const BarItem& item : action_bar())
    if (id == item.id) return &item;
  return nullptr;
}

bool bar_enabled(BarAction action, const BarContext& ctx) {
  for (const BarItem& item : action_bar())
    if (item.action == action) return item.enabled(ctx);
  return false;
}

}  // namespace tetopath
