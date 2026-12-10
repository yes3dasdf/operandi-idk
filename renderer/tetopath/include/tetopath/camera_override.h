// tetopath — transient view-camera override shared by the viewport navigation
// layer and both render backends.
//
// The override is view state, not document state: it is never folded into the
// live fingerprint and never edits the scene's production Camera item. A
// viewport may render through it freely; applying the view back to the render
// camera is an explicit, separate document edit.
#pragma once

#include "tetopath/vec.h"

namespace tetopath {

struct CameraOverride {
  bool enabled = false;
  Vec3 position{0, 1.2, 4.5};
  Vec3 target{0, 0.5, 0};
  Vec3 up{0, 1, 0};
  bool ortho = false;
  double fov = 39.0;          // vertical degrees, authoritative when enabled
  double ortho_width = 5.0;   // world units across the image width
};

}  // namespace tetopath
