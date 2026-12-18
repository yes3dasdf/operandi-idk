// tetopath — shader contract smoke.
//
// The generated manifest is the runtime binding truth. This test checks it
// against include/tetopath/shader_contract.h without touching Metal: entry
// names, descriptor sets/bindings, MSL buffer indices, optional dummies,
// workgroup sizes, and every host/kernel struct size that the host validates.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "tetopath/json.h"
#include "tetopath/shader_contract.h"

using namespace tetopath;

namespace {

int g_checks = 0;

void ok(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", g_checks, what.c_str());
    std::exit(1);
  }
}

std::string read_text(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::string manifest_path(int argc, char** argv) {
  if (argc > 1) return argv[1];
  if (const char* env = std::getenv("TETOPATH_SHADER_MANIFEST")) return env;
  for (const char* c : {"build/shader_manifest.json", "shader_manifest.json"}) {
    if (!read_text(c).empty()) return c;
  }
  return "build/shader_manifest.json";
}

const json::Value* find_entry(const json::Value& root, const char* name) {
  const json::Value* entries = root.at("entries").get();
  if (!entries || entries->kind != json::Value::kArray) return nullptr;
  for (const auto& e : entries->arr) {
    if (e && e->s("name") == name) return e.get();
  }
  return nullptr;
}

const json::Value* find_binding(const json::Value& entry, uint32_t set,
                                uint32_t binding) {
  const json::Value* bindings = entry.at("bindings").get();
  if (!bindings || bindings->kind != json::Value::kArray) return nullptr;
  for (const auto& b : bindings->arr) {
    if (!b) continue;
    if (uint32_t(b->d("set")) == set && uint32_t(b->d("binding")) == binding)
      return b.get();
  }
  return nullptr;
}

uint32_t struct_size_by_key(const json::Value& entry, const char* name) {
  const json::Value* structs = entry.at("structs").get();
  if (!structs || !structs->is_object()) return 0;
  for (const auto& kv : structs->obj) {
    if (kv.first == name) return uint32_t(kv.second->num);
  }
  return 0;
}

void check_function_constants(const json::Value& entry,
                              const uint32_t* expected, size_t count) {
  const std::string entry_name = entry.s("name");
  const json::Value* fcs = entry.at("function_constants").get();
  ok(fcs && fcs->kind == json::Value::kArray,
     entry_name + " has function_constants[]");
  ok(fcs->arr.size() == count,
     entry_name + " declares " + std::to_string(count) +
         " function constants");
  for (size_t i = 0; i < count; ++i) {
    const uint32_t index = expected[i];
    const json::Value* found = nullptr;
    for (const auto& fc : fcs->arr) {
      if (fc && uint32_t(fc->d("index")) == index) found = fc.get();
    }
    const std::string where =
        entry_name + " function_constant " + std::to_string(index) + " (" +
        shader::kFunctionConstantNames[index] + ")";
    ok(found != nullptr, where + " is declared");
    ok(found->s("name") == shader::kFunctionConstantNames[index],
       where + " name");
    ok(found->s("type") == "bool", where + " type is bool");
  }
}

void check_entry(const json::Value& entry, const shader::BindingSpec* specs,
                 size_t count, const char* origin,
                 uint32_t workgroup_x = shader::kWorkgroupX,
                 uint32_t workgroup_y = shader::kWorkgroupY) {
  const std::string entry_name = entry.s("name");
  ok(entry.s("origin") == origin, entry_name + " origin is " + origin);
  const json::Value* bindings = entry.at("bindings").get();
  ok(bindings && bindings->kind == json::Value::kArray,
     entry_name + " has bindings[]");
  ok(bindings->arr.size() == count,
     entry_name + " has " + std::to_string(count) + " bindings");

  const json::Value* wg = entry.at("workgroup_size").get();
  ok(wg && wg->kind == json::Value::kArray && wg->arr.size() == 3,
     entry_name + " has a 3D workgroup size");
  ok(uint32_t(wg->arr[0]->num) == workgroup_x &&
         uint32_t(wg->arr[1]->num) == workgroup_y &&
         uint32_t(wg->arr[2]->num) == 1,
     entry_name + " workgroup is " + std::to_string(workgroup_x) + "x" +
         std::to_string(workgroup_y) + "x1");

  for (size_t i = 0; i < count; ++i) {
    const shader::BindingSpec& s = specs[i];
    const json::Value* b = find_binding(entry, s.set, s.binding);
    const std::string where = entry_name + " set " + std::to_string(s.set) +
                              " binding " + std::to_string(s.binding) + " (" +
                              s.role + ")";
    ok(b != nullptr, where + " exists");
    ok(uint32_t(b->d("msl_index")) == s.msl_index,
       where + " MSL index " + std::to_string(s.msl_index));
    ok(b->s("type") == s.type, where + " type " + s.type);
    ok(b->s("role") == s.role, where + " role");
    ok(b->boolean_of("optional") == s.optional, where + " optional flag");
    ok(uint32_t(b->d("dummy_bytes")) == s.dummy_bytes,
       where + " dummy size " + std::to_string(s.dummy_bytes));
  }
}

void check_keys() {
  using namespace tetopath::shader;
  const ShaderKey transport = default_key(Entry::Transport);
  const ShaderKey film = default_key(Entry::Film);
  ok(transport.valid(), "default transport key is valid");
  ok(film.valid(), "default film key is valid");
  ok(std::strcmp(transport.name(), kTransportEntry) == 0,
     "transport key names the transport entry");
  ok(std::strcmp(film.name(), kFilmEntry) == 0, "film key names the film entry");
  ok(transport.hash() == transport.hash(), "key hash is deterministic");
  ok(transport.hash() != film.hash(), "entry changes the key hash");

  ShaderKey k = transport;
  k.features = kFeatureAll;
  ok(k.valid(), "all declared feature bits form a valid key");

  k = transport;
  k.features = kFeatureReserved;
  ok(!k.valid() && std::strcmp(k.invalid_reason(), "reserved feature bit set") == 0,
     "reserved feature bit is rejected before dispatch");
  k = transport;
  k.features = uint16_t(1u << 15);
  ok(!k.valid(), "bit 15 is reserved");

  k = transport;
  k.entry = uint8_t(kEntryCount);
  ok(!k.valid(), "unknown entry is rejected");
  k = transport;
  k.mode = 1;
  ok(!k.valid(), "unbuilt mode is rejected");
  k = transport;
  k.math = 1;
  ok(!k.valid(), "fast-math variant is rejected");
  k = transport;
  k.reserved[2] = 1;
  ok(!k.valid(), "reserved key byte is rejected");

  k = transport;
  k.features = kFeatureAdaptive;
  ok(k.valid() && k.hash() != transport.hash(),
     "a used feature bit changes the key hash");

  // OV4: the function-constant index space and the per-entry feature masks are
  // the closed contract the manifest and device.mm both check.
  ok(kFunctionConstantCount == 5, "contract declares five function constants");
  ok(kFunctionConstantFeatures[kFcAovGeometry] == kFeatureAovGeometry,
     "aov_geometry constant maps to its feature bit");
  ok(kFunctionConstantFeatures[kFcAovSurface] == kFeatureAovSurface,
     "aov_surface constant maps to its feature bit");
  ok(kFunctionConstantFeatures[kFcAdaptive] == kFeatureAdaptive,
     "adaptive constant maps to its feature bit");
  ok(kFunctionConstantFeatures[kFcImages] == kFeatureImages,
     "images constant maps to its feature bit");
  ok(kFunctionConstantFeatures[kFcMeshBvh] == kFeatureMeshBvh,
     "mesh_bvh constant maps to its feature bit");
  ok(std::strcmp(kFunctionConstantNames[kFcAovGeometry], "aov_geometry") == 0,
     "function-constant names are stable");
  ok(kShaderVariantCap >= 2, "variant cap admits more than the default key");

  ok(feature_mask_for_entry(Entry::Transport) == kFeatureAll,
     "transport consumes every declared feature");
  ok(feature_mask_for_entry(Entry::Film) == kFeatureAdaptive,
     "film consumes only the adaptive bit");
  ok(feature_mask_for_entry(Entry::CausticTrace) ==
         uint16_t(kFeatureImages | kFeatureMeshBvh),
     "caustic trace consumes images and mesh bits");

  k = default_key(Entry::Film);
  k.features = kFeatureImages;
  ok(!k.valid() &&
         std::strcmp(k.invalid_reason(), "feature bit unused by entry") == 0,
     "a bit the entry does not consume is rejected");
  k = default_key(Entry::Film);
  k.features = kFeatureAdaptive;
  ok(k.valid(), "film accepts the adaptive bit");
}

}  // namespace

int main(int argc, char** argv) {
  check_keys();

  const std::string path = manifest_path(argc, argv);
  const std::string text = read_text(path);
  ok(!text.empty(), "manifest exists: " + path);

  std::string err;
  json::ValuePtr root = json::parse(text, &err);
  ok(root && root->is_object(), "manifest parses: " + (err.empty() ? path : err));

  ok(uint32_t(root->d("schema")) == shader::kContractSchema,
     "manifest schema is " + std::to_string(shader::kContractSchema));
  ok(uint32_t(root->d("contract_version")) == shader::kContractVersion,
     "manifest contract_version is " + std::to_string(shader::kContractVersion));
  const std::string hash = root->s("contract_hash");
  ok(hash.rfind("0x", 0) == 0 && hash.size() == 18,
     "manifest has a 64-bit contract_hash");
  {
    const json::Value* entries = root->at("entries").get();
    ok(entries && entries->kind == json::Value::kArray &&
           entries->arr.size() == shader::kEntryCount,
       "manifest has " + std::to_string(shader::kEntryCount) + " entries");
  }

  // OV4b: the MSL array size is a literal in the kernel (an argument-buffer
  // struct cannot read a host constant), so pin it to the contract here.
  {
    const std::string kernels = read_text("src/gpu/kernels.metal");
    ok(!kernels.empty(), "kernels.metal exists for the image cap check");
    const std::string needle = "#define TETOPATH_MAX_IMAGES ";
    const size_t at = kernels.find(needle);
    ok(at != std::string::npos,
       "kernels.metal defines TETOPATH_MAX_IMAGES");
    if (at != std::string::npos) {
      const size_t start = at + needle.size();
      const size_t end = kernels.find_first_not_of("0123456789", start);
      const std::string digits = kernels.substr(start, end - start);
      const unsigned long cap = std::strtoul(digits.c_str(), nullptr, 10);
      ok(cap == shader::kMaxImageTextures,
         "TETOPATH_MAX_IMAGES (" + digits + ") matches kMaxImageTextures (" +
             std::to_string(shader::kMaxImageTextures) + ")");
    }
  }

  // Realistic lens (design 25 §6g): the Frame carries a fixed surface array,
  // so the MSL literal is pinned to the contract header here.
  {
    const std::string kernels = read_text("src/gpu/kernels.metal");
    const std::string needle = "#define TETOPATH_MAX_LENS_SURFACES ";
    const size_t at = kernels.find(needle);
    ok(at != std::string::npos,
       "kernels.metal defines TETOPATH_MAX_LENS_SURFACES");
    if (at != std::string::npos) {
      const size_t start = at + needle.size();
      const size_t end = kernels.find_first_not_of("0123456789", start);
      const std::string digits = kernels.substr(start, end - start);
      const unsigned long cap = std::strtoul(digits.c_str(), nullptr, 10);
      ok(cap == shader::kMaxLensSurfaces,
         "TETOPATH_MAX_LENS_SURFACES (" + digits +
             ") matches kMaxLensSurfaces (" +
             std::to_string(shader::kMaxLensSurfaces) + ")");
    }
  }

  // O4 texture transport: the per-program table shape and pointer-array length
  // are likewise literals in the kernel; the emitter and host use the header
  // constants.
  {
    const std::string kernels = read_text("src/gpu/kernels.metal");
    auto check_cap = [&](const char* define, uint32_t expected) {
      const std::string needle = std::string("#define ") + define + " ";
      const size_t at = kernels.find(needle);
      ok(at != std::string::npos,
         std::string("kernels.metal defines ") + define);
      if (at == std::string::npos) return;
      const size_t start = at + needle.size();
      const size_t end = kernels.find_first_not_of("0123456789", start);
      const std::string digits = kernels.substr(start, end - start);
      const unsigned long cap = std::strtoul(digits.c_str(), nullptr, 10);
      ok(cap == expected,
         std::string(define) + " (" + digits + ") matches the contract (" +
             std::to_string(expected) + ")");
    };
    check_cap("TETOPATH_MAX_OSL_TEXTURES", shader::kMaxOslTextures);
    check_cap("TETOPATH_MAX_OSL_PROGRAMS", shader::kMaxOslPrograms);
    check_cap("TETOPATH_OSL_PRINT_RING_CAPACITY",
              shader::kOslPrintRingCapacity);
    check_cap("TETOPATH_OSL_PRINT_MAX_ARGS", shader::kOslPrintMaxArgs);
  }

  const json::Value* transport = find_entry(*root, shader::kTransportEntry);
  ok(transport != nullptr,
     std::string("manifest contains ") + shader::kTransportEntry);
  check_entry(*transport, shader::kTransportBindings,
              shader::kTransportBindingCount, "native-msl");
  ok(struct_size_by_key(*transport, "Frame") == shader::kTransportFrameBytes,
     "transport Frame size is " + std::to_string(shader::kTransportFrameBytes));
  ok(struct_size_by_key(*transport, "TriGeom") == shader::kTriGeomBytes,
     "transport TriGeom size is " + std::to_string(shader::kTriGeomBytes));
  ok(struct_size_by_key(*transport, "TriShade") == shader::kTriShadeBytes,
     "transport TriShade size is " + std::to_string(shader::kTriShadeBytes));
  ok(struct_size_by_key(*transport, "Node") == shader::kNodeBytes,
     "transport Node size is " + std::to_string(shader::kNodeBytes));
  ok(struct_size_by_key(*transport, "Material") == shader::kMaterialBytes,
     "transport Material size is " + std::to_string(shader::kMaterialBytes));
  ok(struct_size_by_key(*transport, "LayerOp") == shader::kLayerOpBytes,
     "transport LayerOp size is " + std::to_string(shader::kLayerOpBytes));
  ok(struct_size_by_key(*transport, "Texture") == shader::kTextureBytes,
     "transport Texture size is " + std::to_string(shader::kTextureBytes));
  ok(struct_size_by_key(*transport, "OslSdf") == shader::kSdfBytes,
     "transport OslSdf size is " + std::to_string(shader::kSdfBytes));
  {
    const uint32_t transport_fcs[] = {
        shader::kFcAovGeometry, shader::kFcAovSurface, shader::kFcAdaptive,
        shader::kFcImages,      shader::kFcMeshBvh,
    };
    check_function_constants(*transport, transport_fcs,
                             sizeof(transport_fcs) / sizeof(uint32_t));
  }

  const json::Value* film = find_entry(*root, shader::kFilmEntry);
  ok(film != nullptr, std::string("manifest contains ") + shader::kFilmEntry);
  check_entry(*film, shader::kFilmBindings, shader::kFilmBindingCount,
              "native-msl");
  ok(struct_size_by_key(*film, "FilmFrame") == shader::kFilmFrameBytes,
     "film FilmFrame size is " + std::to_string(shader::kFilmFrameBytes));
  {
    const uint32_t film_fcs[] = {shader::kFcAdaptive};
    check_function_constants(*film, film_fcs, 1);
  }

  ok(film->at("reflection") == nullptr,
     "native film entry has no SPIR-V reflection block");

  // OV6/R1: the display tail is a declared native entry with the same
  // direct-binding shape as the film resolve and no function constants.
  const json::Value* display = find_entry(*root, shader::kDisplayEntry);
  ok(display != nullptr,
     std::string("manifest contains ") + shader::kDisplayEntry);
  check_entry(*display, shader::kDisplayBindings,
              shader::kDisplayBindingCount, "native-msl");
  ok(struct_size_by_key(*display, "DisplayFrame") ==
         shader::kDisplayFrameBytes,
     "display DisplayFrame size is " +
         std::to_string(shader::kDisplayFrameBytes));
  check_function_constants(*display, nullptr, 0);

  // PF6: every chain entry shares the display frame (chain layout + knobs) and
  // one required chain buffer. This is the four-file bump check: kernels.metal,
  // entries.json, the generated manifest, and shader_contract.h must agree on
  // the ten entry names, both bindings, and the 320 B frame.
  const char* post_entries[shader::kPostEntryCount] = {
      shader::kPostSeedEntry,          shader::kPostBloomLevelEntry,
      shader::kPostBloomAddEntry,      shader::kPostBox3Entry,
      shader::kPostFlareSourcesEntry,  shader::kPostFlareAddEntry,
      shader::kPostGlareLevelEntry,    shader::kPostGlareAccumulateEntry,
      shader::kPostGlareAddEntry,      shader::kPostChromaEntry,
      shader::kPostVignetteEntry,
  };
  for (const char* name : post_entries) {
    const json::Value* post_entry = find_entry(*root, name);
    ok(post_entry != nullptr, std::string("manifest contains ") + name);
    check_entry(*post_entry, shader::kPostBindings,
                shader::kPostBindingCount, "native-msl");
    ok(struct_size_by_key(*post_entry, "DisplayFrame") ==
           shader::kDisplayFrameBytes,
       std::string(name) + " DisplayFrame size is " +
           std::to_string(shader::kDisplayFrameBytes));
    check_function_constants(*post_entry, nullptr, 0);
  }

  // P4 MetalFX seam: two native display-stage entries. The prepare entry
  // declares the shared 16 B frame and both buffer/texture halves; the resolve
  // entry declares the frame, destination buffer and denoised texture.
  const json::Value* denoise_prepare =
      find_entry(*root, shader::kDenoisePrepareEntry);
  ok(denoise_prepare != nullptr,
     std::string("manifest contains ") + shader::kDenoisePrepareEntry);
  check_entry(*denoise_prepare, shader::kDenoisePrepareBindings,
              shader::kDenoisePrepareBindingCount, "native-msl");
  ok(struct_size_by_key(*denoise_prepare, "DenoiseFrame") ==
         shader::kDenoiseFrameBytes,
     "denoise_prepare DenoiseFrame size is " +
         std::to_string(shader::kDenoiseFrameBytes));
  check_function_constants(*denoise_prepare, nullptr, 0);

  const json::Value* denoise_resolve =
      find_entry(*root, shader::kDenoiseResolveEntry);
  ok(denoise_resolve != nullptr,
     std::string("manifest contains ") + shader::kDenoiseResolveEntry);
  check_entry(*denoise_resolve, shader::kDenoiseResolveBindings,
              shader::kDenoiseResolveBindingCount, "native-msl");
  ok(struct_size_by_key(*denoise_resolve, "DenoiseFrame") ==
         shader::kDenoiseFrameBytes,
     "denoise_resolve DenoiseFrame size is " +
         std::to_string(shader::kDenoiseFrameBytes));
  check_function_constants(*denoise_resolve, nullptr, 0);

  const json::Value* caustic_trace =
      find_entry(*root, shader::kCausticTraceEntry);
  ok(caustic_trace != nullptr,
     std::string("manifest contains ") + shader::kCausticTraceEntry);
  check_entry(*caustic_trace, shader::kCausticTraceBindings,
              shader::kCausticTraceBindingCount, "native-msl",
              shader::kCausticWorkgroupX, 1);
  ok(struct_size_by_key(*caustic_trace, "Photon") == shader::kCausticPhotonBytes,
     "caustic Photon size is " +
         std::to_string(shader::kCausticPhotonBytes));
  ok(struct_size_by_key(*caustic_trace, "CausticParams") ==
         shader::kCausticParamsBytes,
     "caustic CausticParams size is " +
         std::to_string(shader::kCausticParamsBytes));
  {
    const uint32_t caustic_fcs[] = {shader::kFcImages, shader::kFcMeshBvh};
    check_function_constants(*caustic_trace, caustic_fcs, 2);
  }

  std::printf("shader_contract_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
