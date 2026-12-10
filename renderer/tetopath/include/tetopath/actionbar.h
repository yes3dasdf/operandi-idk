// tetopath — bottom action-bar catalog (docs/design/24-bottom-action-bar.md).
//
// The bar is a view over existing state: actions are intents, not renderer
// calls. They never write the scene, never touch the supervisor, and are not
// folded into the live fingerprint. The shell renders this fixed order.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace tetopath {

enum class BarAction { kBeauty, kKernel, kCamera, kPasses, kMaterials, kLog };

struct BarContext {
  bool has_kernel_item = false;
  bool has_render = false;
  bool has_log = false;
  size_t pass_count = 0;
};

struct BarItem {
  BarAction action;
  const char* id;
  const char* label;
  const char* tooltip;
  bool (*enabled)(const BarContext&);
};

const std::vector<BarItem>& action_bar();
const BarItem* find_bar_item(std::string_view id);
bool bar_enabled(BarAction action, const BarContext& ctx);

}  // namespace tetopath
