// tetopath — MaterialX document import into the material catalog.
//
// The importer reads a MaterialX document and maps each surface material into
// the same scene-shaped subgraphs the material library already stores. The
// supported surface families are `standard_surface`, `open_pbr_surface`,
// `gltf_pbr`, `disney_principled`, and `usd_preview_surface`. It does not add a
// second material system or a render-time shader evaluator: textures become
// `TexImage` nodes, supported scalar/colour channels (including inline emission
// and bump detail) become inline `Material` channels, and every approximation
// or unsupported source feature is recorded in the entry report.
//
// Contract: docs/design/33-materialx-import.md.
#pragma once
#include <string>

#include "tetopath/library.h"

namespace tetopath {

// Stable importer/source identity written into LibrarySource and entry ids.
inline constexpr const char* kMaterialXImporter = "tetopath-materialx";
inline constexpr const char* kMaterialXAssetMode = "reference";

// Reads one `.mtlx` document (including its XML includes, resolved relative to
// the document) and replaces `out` with a catalog containing one entry per
// material node. Every material is emitted, even when its shader is outside the
// supported surface families; such entries carry an unsupported report row and
// a neutral fallback material so nothing disappears silently.
//
// Returns false with a message for unreadable/invalid XML or when the document
// contains no material nodes. On failure `out` is left untouched.
bool import_materialx_file(const std::string& path, MaterialLibrary* out,
                           std::string* err);

// Same contract for an in-memory document. `source_path` is only used for
// identity and relative texture resolution; it does not need to exist.
bool import_materialx_text(const std::string& xml,
                           const std::string& source_path,
                           MaterialLibrary* out, std::string* err);

}  // namespace tetopath
