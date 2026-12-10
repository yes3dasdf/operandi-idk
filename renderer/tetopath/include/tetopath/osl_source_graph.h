// tetopath — OSL source to native graph seed (docs/design/67).
//
// The OSL front end (design/65) already turns `.osl` into an AST and an
// `ir::Module` for the MSL path. This module starts the other direction: a
// straight-line scalar OSL body becomes the native node graph the editor and
// the F8a plan already understand.
//
// The supported slice is deliberately small and closed:
//
//   numeric input parameter       -> Value node (its default is the `value`)
//   numeric local declaration     -> Value / math / Relay node named after it
//   output = mix(a, b, factor)    -> Mix node
//   output = a + b / a - b / a*b  -> Add / Subtract / Multiply / Divide
//   output = min(a, b) / max(a,b) -> Minimum / Maximum
//   output = input or local       -> Relay pass-through node
//
// Nested expressions lower recursively. Anything outside the slice — control
// flow, colour/vector/string parameters, uninitialised or shadowing locals —
// is a located error instead of a partial graph. The first reference is the
// MIT-licensed appleseed `as_float_mix.osl` (see docs/design/67).
#pragma once

#include <string>

#include "tetopath/scene.h"

namespace tetopath {

// Provenance for one build. `role` is currently always "pattern": the builder
// only reflects scalar outputs, not Stage A surface slots or closures.
struct OslSourceGraphInfo {
  std::string shader_name;
  std::string source_path;
  std::string frontend_version;
  std::string role = "pattern";
};

// Parse `source` (diagnostic spelling `path`) and replace `*scene` with the
// native node representation. Returns false and leaves `*scene` empty on the
// first unsupported construct; `*err` carries `path:line:column: message`.
bool build_osl_source_graph(const std::string& source, const std::string& path,
                            Scene* scene, OslSourceGraphInfo* info,
                            std::string* err);

// Same as above for a file. Includes resolve relative to the file's directory,
// through the normal front-end preprocessor.
bool build_osl_source_graph_file(const std::string& path, Scene* scene,
                                 OslSourceGraphInfo* info, std::string* err);

}  // namespace tetopath
