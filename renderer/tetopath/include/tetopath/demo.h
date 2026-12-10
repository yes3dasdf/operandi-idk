// tetopath — built-in demo scene (Phase 1 exit-criterion scene):
// a Lambert sphere over an infinite plane, lit by a "sun" item + sky.
#pragma once
#include "tetopath/scene.h"

namespace tetopath {

// Builds the demo scene graph in memory. Overwrite-controlled: returns the
// same layout `render demo` writes.
Scene make_demo_scene();

// Phase 3 showcase: a metal sphere and a checker-textured diffuse floor,
// assigned through `Material.output → shape.material` links.
Scene make_material_scene();

}  // namespace tetopath
