// tetopath — plan-time OSL program (Stage A surface, Stage B closure).
#include "tetopath/osl_program.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include "osl/frontend/frontend.h"
#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"
#include "tetopath/osl_closure.h"
#include "tetopath/shader_name.h"

namespace tetopath {
namespace {

std::string lower_ascii(std::string value) {
  for (char& c : value)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

bool ends_with_extension(const std::string& path, const char* extension) {
  const size_t length = path.size();
  const size_t suffix = std::strlen(extension);
  if (length < suffix) return false;
  return lower_ascii(path.substr(length - suffix)) == extension;
}

std::string trim(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
    ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
    --end;
  return text.substr(begin, end - begin);
}

std::string read_text_file(const std::string& path, bool* ok) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    *ok = false;
    return {};
  }
  std::ostringstream text;
  text << file.rdbuf();
  *ok = true;
  return text.str();
}

bool channel_is_nonempty(const Item& item, const char* name) {
  const Channel* channel = item.find(name);
  return channel && channel->type == Channel::kString && !channel->s.empty();
}

const char* slot_type_text(osl::BaseType base) {
  switch (base) {
    case osl::BaseType::kInt: return "int";
    case osl::BaseType::kFloat: return "float";
    case osl::BaseType::kColor: return "color";
    case osl::BaseType::kPoint: return "point";
    case osl::BaseType::kVector: return "vector";
    case osl::BaseType::kNormal: return "normal";
    case osl::BaseType::kMatrix: return "matrix";
    case osl::BaseType::kString: return "string";
    case osl::BaseType::kClosure: return "closure";
    case osl::BaseType::kStruct: return "struct";
    case osl::BaseType::kVoid: return "void";
  }
  return "void";
}

bool parse_double(const std::string& text, double* out) {
  if (text.empty()) return false;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == text.c_str()) return false;
  while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
  if (*end) return false;
  *out = value;
  return true;
}

bool parse_int(const std::string& text, long long* out) {
  if (text.empty()) return false;
  char* end = nullptr;
  const long long value = std::strtoll(text.c_str(), &end, 10);
  if (end == text.c_str()) return false;
  while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
  if (*end) return false;
  *out = value;
  return true;
}

std::string default_text(const std::vector<osl::DefaultValue>& defaults) {
  std::string out;
  for (size_t i = 0; i < defaults.size(); ++i) {
    if (i) out += ' ';
    out += defaults[i].text;
  }
  return out;
}

bool fail(std::string* err, const std::string& message) {
  if (err) *err = message;
  return false;
}

}  // namespace

bool build_osl_program(const Scene& scene, const Item& shader_item,
                       const std::string& base_dir,
                       std::shared_ptr<const PlanOslProgram>* out,
                       std::string* err) {
  if (!out) return fail(err, "internal: null OSL program output");
  out->reset();
  const std::string owner = "OslShader '" + shader_item.name + "'";

  const std::string role =
      lower_ascii(scene.eval_string(shader_item, "role", "surface"));
  if (role != "surface" && role != "closure" && role != "pattern")
    return fail(err, owner + ".role: '" + role +
                          "' is not implemented (supports 'surface' Stage A, "
                          "'closure' Stage B and 'pattern' outputs; volume/"
                          "displacement are later slices)");

  const bool has_path = channel_is_nonempty(shader_item, "source");
  const bool has_inline = channel_is_nonempty(shader_item, "sourceInline");
  if (has_path && has_inline)
    return fail(err, owner +
                          ": source and sourceInline are mutually exclusive");
  if (!has_path && !has_inline)
    return fail(err, owner + ": missing source (.oso path) or sourceInline");

  std::string path;
  std::string text;
  if (has_path) {
    path = scene.eval_string(shader_item, "source", "");
    bool ok = false;
    text = read_text_file(path, &ok);
    if (!ok && !base_dir.empty()) {
      const std::string alternate = base_dir + path;
      text = read_text_file(alternate, &ok);
      if (ok) path = alternate;
    }
    if (!ok)
      return fail(err, owner + ".source: cannot read '" +
                            scene.eval_string(shader_item, "source", "") + "'");
  } else {
    text = scene.eval_string(shader_item, "sourceInline", "");
  }

  // Source-kind routing (design/65 F6). A `.osl` source goes through the
  // in-repo front end; `.oso` bytecode keeps the committed reader. Inline
  // source is OSL text unless it carries the oslc bytecode header. An unknown
  // extension is a named plan error rather than a guessed parser.
  enum class SourceKind { kOso, kOsl };
  SourceKind kind = SourceKind::kOso;
  if (has_path) {
    if (ends_with_extension(path, ".osl")) {
      kind = SourceKind::kOsl;
    } else if (ends_with_extension(path, ".oso")) {
      kind = SourceKind::kOso;
    } else {
      return fail(err, owner + ".source: '" + path +
                            "' has no .oso/.osl extension; the plan supports "
                            "committed bytecode (.oso) and OSL source (.osl)");
    }
  } else if (text.rfind("OpenShadingLanguage", 0) != 0) {
    kind = SourceKind::kOsl;
  }

  osl::ir::Module module;
  osl::frontend::CompileResult compiled;
  std::string frontend_version;
  std::string source_cache_token;
  if (kind == SourceKind::kOsl) {
    // The front end lowers OSL source to the same `ir::Module` the `.oso`
    // reader builds, so the emitter/plan/transport below are unchanged.
    // Include resolution: quote-includes resolve against the source file's
    // directory (the options path must therefore be the resolved path, so
    // base_dir-relative scenes still find their headers), then the built-in
    // `stdosl.h` prelude answers the standard declarations. There is no
    // compiler process: the front end runs in-process.
    osl::frontend::CompileOptions compile_options;
    compile_options.lower_to_ir = true;
    compile_options.path = has_path ? path : "<inline>";
    // F5: the authored role is verified against the interface the source
    // declares. A mismatch is a located front-end error, not a silent
    // override by the plan.
    compile_options.role =
        role == "surface"
            ? osl::frontend::ShaderRole::kSurface
            : role == "closure" ? osl::frontend::ShaderRole::kClosure
                                : osl::frontend::ShaderRole::kPattern;
    osl::frontend::DiagnosticSink diagnostics;
    compiled =
        osl::frontend::compile_osl_source(text, compile_options, &diagnostics);
    if (!compiled.ok)
      return fail(err, owner + ": " +
                            trim(diagnostics.format(compiled.sources)));
    // Hash before moving the module out; the token also covers include files.
    source_cache_token = osl::frontend::source_cache_token(compiled);
    module = std::move(compiled.module);
    frontend_version = compiled.frontend_version;
  } else {
    osl::Program program;
    osl::ParseError parse_error;
    if (!osl::parse_oso(text, &program, &parse_error))
      return fail(err, owner + ": " + parse_error.format());

    osl::ir::Module ir_module;
    osl::ir::IrError ir_error;
    if (!osl::ir::build_ir(program, &ir_module, &ir_error))
      return fail(err, owner + ": " + ir_error.format());
    module = std::move(ir_module);
  }

  // Plan-time image cache shared by `gettextureinfo` metadata queries and the
  // texture transport upload. The emitter sees only names, so the plan layer
  // owns path resolution and decoding; caching means a shader that queries an
  // image and also samples it decodes the file once.
  struct CachedImage {
    std::string path;
    PlanImage image;
  };
  std::map<std::string, CachedImage> image_cache;
  auto resolve_image = [&](const std::string& name, const CachedImage** out,
                           std::string* resolve_error) -> bool {
    const auto found = image_cache.find(name);
    if (found != image_cache.end()) {
      *out = &found->second;
      return true;
    }
    auto load = [](const std::string& file, PlanImage* decoded,
                   std::string* decode_error) {
      return is_volume_image(file)
                 ? load_volume(file, decoded, decode_error)
                 : load_image(file, decoded, decode_error);
    };
    std::string path = name;
    PlanImage image;
    std::string image_error;
    if (!load(path, &image, &image_error) && !base_dir.empty()) {
      const std::string alternate = base_dir + path;
      std::string alternate_error;
      if (load(alternate, &image, &alternate_error)) {
        path = alternate;
        image_error.clear();
      } else {
        image_error = alternate_error;
      }
    }
    if (!image_error.empty()) {
      if (resolve_error) *resolve_error = image_error;
      return false;
    }
    CachedImage cached;
    cached.path = std::move(path);
    cached.image = std::move(image);
    const auto inserted = image_cache.emplace(name, std::move(cached));
    *out = &inserted.first->second;
    return true;
  };

  osl::MslEmitOptions options;
  options.role = role;
  // Plan provenance lands in the manifest (design/65 F6).
  options.source_kind = kind == SourceKind::kOsl ? "osl" : "oso";
  options.frontend_version = frontend_version;
  // `gettextureinfo` folds constant filenames to metadata literals. The
  // resolver returns the decoded extent/channel count; an unreadable file is a
  // named plan error, never an uninitialised destination.
  options.texture_info =
      [&](const std::string& name, osl::MslTextureInfo* info,
          std::string* info_error) -> bool {
    const CachedImage* cached = nullptr;
    if (!resolve_image(name, &cached, info_error)) return false;
    info->width = cached->image.width;
    info->height = cached->image.height;
    info->depth = cached->image.depth;
    info->channels = cached->image.channels;
    return true;
  };
  osl::MslArtifact artifact;
  osl::MslError msl_error;
  if (!osl::emit_msl(module, options, &artifact, &msl_error))
    return fail(err, owner + ": " + msl_error.format());

  // String input parameters are plan-time constants. Resolve each one from the
  // authored `param.<name>` channel or the `.oso` default before image
  // resolution; a parameter-bound texture uses this value as its filename.
  std::map<std::string, std::string> string_param_values;
  for (int index : module.params) {
    const osl::ir::Value& value =
        module.values[static_cast<size_t>(index)];
    if (value.type.base != osl::BaseType::kString) continue;
    if (value.type.array_len != 0)
      return fail(err, owner + ".param." + value.name +
                            ": string arrays are not supported by the OSL "
                            "plan");
    std::string fallback;
    if (!value.defaults.empty()) {
      if (value.defaults.size() != 1 ||
          value.defaults[0].kind != osl::DefaultValue::Kind::kString)
        return fail(err, owner + ".param." + value.name +
                              ": malformed string default");
      fallback = value.defaults[0].text;
    }
    const std::string channel = "param." + value.name;
    const Channel* authored_channel = shader_item.find(channel);
    if (authored_channel && authored_channel->type != Channel::kString)
      return fail(err, owner + ".param." + value.name +
                            ": string parameters require a string channel");
    string_param_values[value.name] =
        scene.eval_string(shader_item, channel, fallback);
  }

  // Stage A texture transport (docs/design/29 §5.5). The emitter has already
  // resolved every constant filename/option; a parameter-bound binding names
  // the string parameter instead. Plan resolution loads the pixels once so the
  // Metal dispatch can encode a nested argument table without file I/O. A
  // `texture3d` binding must resolve to a `.tvox` volume with depth > 1; a 2D
  // image in that slot (or a volume in a 2D slot) is a named plan error rather
  // than a silent reinterpretation.
  std::vector<PlanOslTexture> plan_textures;
  for (const osl::MslTexture& texture : artifact.textures) {
    std::string filename = texture.name;
    if (!texture.param.empty()) {
      const auto found = string_param_values.find(texture.param);
      if (found == string_param_values.end())
        return fail(err, owner + ".texture parameter '" + texture.param +
                              "': emitter named a parameter the plan did not "
                              "reflect");
      filename = found->second;
      if (filename.empty())
        return fail(err, owner + ".texture parameter '" + texture.param +
                              "': the resolved filename is empty");
    }
    const CachedImage* cached = nullptr;
    std::string image_error;
    if (!resolve_image(filename, &cached, &image_error))
      return fail(err, owner + ".texture '" + filename + "'" +
                            (texture.param.empty()
                                 ? ""
                                 : " (parameter '" + texture.param + "')") +
                            ": " + image_error);
    const bool volume = cached->image.depth > 1;
    if (texture.kind == 1 && !volume)
      return fail(err, owner + ".texture '" + filename +
                            "': texture3d needs a volume image with depth > 1 "
                            "(use a .tvox volume)");
    if (texture.kind != 1 && volume)
      return fail(err, owner + ".texture '" + filename +
                            "': a volume image cannot bind to a 2D texture or "
                            "environment lookup");
    PlanOslTexture plan_texture;
    plan_texture.kind = texture.kind;
    plan_texture.wrap = texture.wrap;
    plan_texture.srgb = texture.srgb;
    plan_texture.param = texture.param;
    plan_texture.path = cached->path;
    plan_texture.image = cached->image;
    plan_textures.push_back(std::move(plan_texture));
  }
  if (artifact.link_entry.empty())
    return fail(err, owner + ": emitter did not produce the link wrapper "
                          "for shader '" + module.shader_name + "'");

  // Content identity. The emitter ABI names (entry/result/params structs)
  // always carry the IR hash, so generated code stays content-addressed for
  // both source kinds. The plan cache identity (`source_hash`, which the GPU
  // library cache keys on) is the IR token for `.oso` bytecode; for `.osl`
  // source it is `frontend::source_cache_token`, which mixes the front-end
  // version and every include file's content (design/65 F6), so a front-end
  // update or an edited header invalidates compiled programs even when the IR
  // happens to match an older build.
  const uint64_t ir_hash = osl::ir::hash_ir(module);
  const std::string ir_token = shader_hash_token(ir_hash);
  const std::string source_hash =
      kind == SourceKind::kOsl ? source_cache_token : ir_token;

  if (role == "surface") {
    if (artifact.result_struct != "OslSurface")
      return fail(err, owner + ": surface emitter result '" +
                            artifact.result_struct +
                            "' is not OslSurface");
    if (!artifact.closure_output.empty() || artifact.closure_packet_bytes != 0)
      return fail(err, owner + ": surface program unexpectedly carries a "
                            "closure packet");
    if (artifact.closure_type_mask != 0)
      return fail(err, owner + ": surface program unexpectedly carries a "
                            "closure type mask");
    if (artifact.closure_flag_mask != 0)
      return fail(err, owner + ": surface program unexpectedly carries a "
                            "closure flag mask");
    if (!artifact.pattern_outputs.empty())
      return fail(err, owner + ": surface program unexpectedly reflects "
                            "pattern outputs");
  } else if (role == "pattern") {
    const std::string expected = options.prefix + "_result_" + ir_token;
    if (artifact.result_struct != expected)
      return fail(err, owner + ": pattern emitter result '" +
                            artifact.result_struct + "' is not '" + expected +
                            "'");
    if (artifact.pattern_outputs.empty())
      return fail(err, owner + ": pattern emitter reflected no outputs");
    if (!artifact.closure_output.empty() || artifact.closure_packet_bytes != 0 ||
        artifact.closure_type_mask != 0 || artifact.closure_flag_mask != 0)
      return fail(err, owner + ": pattern program unexpectedly carries a "
                            "closure packet/type/flag set");
    if (artifact.slot_mask != 0 || !artifact.surface_slots.empty())
      return fail(err, owner + ": pattern program unexpectedly claims Stage A "
                            "material slots");
    for (const osl::MslOutputLayout& output : artifact.pattern_outputs) {
      if (output.field.empty() || output.name.empty() || output.type.empty() ||
          (output.components != 1 && output.components != 3))
        return fail(err, owner + ": pattern output '" + output.name +
                              "' has an invalid reflected layout");
      if (output.is_int && output.components != 1)
        return fail(err, owner + ": pattern int output '" + output.name +
                              "' must be scalar");
    }
  } else {
    if (artifact.result_struct != "OslClosurePacket")
      return fail(err, owner + ": closure emitter result '" +
                            artifact.result_struct +
                            "' is not OslClosurePacket");
    if (artifact.closure_output.empty())
      return fail(err, owner + ": closure emitter did not name the output");
    if (artifact.closure_packet_bytes != 400)
      return fail(err, owner + ": closure packet is " +
                            std::to_string(artifact.closure_packet_bytes) +
                            " B; the runtime contract is 400 B");
    if ((artifact.closure_type_mask & ~kOslClosureAllTypes) != 0) {
      std::ostringstream mask;
      mask << "0x" << std::hex << artifact.closure_type_mask;
      return fail(err, owner + ": closure type mask " + mask.str() +
                            " names a slot type outside the Stage B contract");
    }
    if ((artifact.closure_flag_mask & ~kOslClosureAllFlags) != 0) {
      std::ostringstream mask;
      mask << "0x" << std::hex << artifact.closure_flag_mask;
      return fail(err, owner + ": closure flag mask " + mask.str() +
                            " names a slot flag outside the Stage B contract");
    }
    if (!artifact.pattern_outputs.empty())
      return fail(err, owner + ": closure program unexpectedly reflects "
                            "pattern outputs");
  }

  auto record = std::make_shared<PlanOslProgram>();
  record->source_path = path;
  record->source_hash = source_hash;
  record->shader_name = module.shader_name;
  record->role = role;
  record->source_kind = kind == SourceKind::kOsl ? "osl" : "oso";
  record->frontend_version = frontend_version;
  record->entry_name = artifact.entry_name;
  record->link_entry = artifact.link_entry;
  record->params_struct = artifact.params_struct;
  record->result_struct = artifact.result_struct;
  record->token = record->source_hash;
  record->msl_source = artifact.source;
  record->manifest_json = artifact.manifest_json;
  record->slot_mask = artifact.slot_mask;
  record->slots = artifact.surface_slots;
  for (const osl::MslOutputLayout& output : artifact.pattern_outputs) {
    PlanOslOutput reflected;
    reflected.name = output.name;
    reflected.field = output.field;
    reflected.type = output.type;
    reflected.components = output.components;
    reflected.is_int = output.is_int;
    record->pattern_outputs.push_back(std::move(reflected));
  }
  record->closure_output = artifact.closure_output;
  record->closure_packet_bytes = artifact.closure_packet_bytes;
  record->closure_type_mask = artifact.closure_type_mask;
  record->closure_flag_mask = artifact.closure_flag_mask;
  record->param_block_bytes = artifact.param_block_bytes;
  record->textures = std::move(plan_textures);
  record->print_sites = std::move(artifact.print_sites);

  // The emitter ABI names carry the IR hash (`ir_token`), not the plan cache
  // token: for `.osl` programs the cache token additionally mixes the
  // front-end version and include hashes, so binding the entry names to
  // `record->token` would fail exactly when that provenance changes while the
  // generated code does not.
  const std::string prefix =
      options.prefix +
      (role == "surface" ? "_shade_" : "_" + role + "_");
  if (record->entry_name.rfind(prefix, 0) != 0 ||
      record->entry_name.size() != prefix.size() + ir_token.size())
    return fail(err, owner + ": emitter entry '" + record->entry_name +
                          "' does not carry its content hash");
  const std::string link_prefix = options.prefix + "_link_";
  if (record->link_entry.rfind(link_prefix, 0) != 0 ||
      record->link_entry.size() != link_prefix.size() + ir_token.size())
    return fail(err, owner + ": emitter link entry '" + record->link_entry +
                          "' does not carry its content hash");

  std::map<std::string, const osl::MslParamLayout*> layout;
  for (const osl::MslParamLayout& param : artifact.params)
    layout[param.name] = &param;

  const int block_bytes = record->param_block_bytes;
  if (block_bytes < 4)
    return fail(err, owner + ": emitted parameter block is smaller than its pad");
  record->param_block.assign(static_cast<size_t>(block_bytes), 0);

  for (int index : module.params) {
    const osl::ir::Value& value =
        module.values[static_cast<size_t>(index)];
    if (osl::ir::is_struct_container(module, index)) continue;
    if (value.type.base == osl::BaseType::kString) {
      // Strings are plan-time constants, not constant-block lanes. Reflect the
      // parameter so callers see the default/authored contract, but leave the
      // offset/bytes at zero: there is nothing to pack into the float block.
      PlanOslParam reflected;
      reflected.name = value.name;
      reflected.type = "string";
      reflected.default_text = default_text(value.defaults);
      reflected.offset = 0;
      reflected.bytes = 0;
      record->params.push_back(reflected);
      const auto resolved = string_param_values.find(value.name);
      if (resolved == string_param_values.end())
        return fail(err, owner + ".param." + value.name +
                              ": string parameter was not resolved");
      record->string_params.push_back({value.name, resolved->second});
      continue;
    }
    const auto found = layout.find(value.name);
    if (found == layout.end())
      return fail(err, owner + ".param." + value.name +
                            ": emitter did not reflect this parameter");
    const osl::MslParamLayout& param = *found->second;
    PlanOslParam reflected;
    reflected.name = value.name;
    reflected.type = value.type.closure ? "closure"
                                        : slot_type_text(value.type.base);
    reflected.default_text = default_text(value.defaults);
    reflected.offset = param.offset;
    reflected.bytes = param.bytes;
    record->params.push_back(reflected);

    if (value.type.array_len != 0)
      return fail(err, owner + ".param." + value.name +
                            ": array parameters are not supported by the "
                            "OSL plan");
    if (value.type.base == osl::BaseType::kMatrix)
      return fail(err, owner + ".param." + value.name +
                            ": matrix parameters are not supported by the "
                            "OSL plan");

    if (osl::ir::has_closure_type(value.type)) {
      // A closure input parameter is one 400-byte packet in the constant
      // block. The scene cannot author it: a closure arrives from a connected
      // shader group, which this slice refuses, so the packet stays empty
      // (the `.oso` default is omitted for closure parameters).
      if (role != "closure")
        return fail(err, owner + ".param." + value.name +
                              ": closure parameters are only in the closure "
                              "role");
      const std::string channel = "param." + value.name;
      if (shader_item.find(channel) != nullptr)
        return fail(err, owner + ".param." + value.name +
                              ": closure parameters cannot be authored; a "
                              "closure packet must be connected");
      if (param.offset < 0 || param.bytes != 400 ||
          param.offset + param.bytes > block_bytes)
        return fail(err, owner + ".param." + value.name +
                              ": closure packet offset/size is outside the "
                              "parameter block");
      continue;
    }

    const std::string channel = "param." + value.name;
    const bool authored = shader_item.find(channel) != nullptr;
    auto write_float = [&](int offset, double number) {
      const float packed = static_cast<float>(number);
      std::memcpy(record->param_block.data() + offset, &packed, sizeof(packed));
    };
    auto write_int = [&](int offset, long long number) {
      const int packed = static_cast<int>(number);
      std::memcpy(record->param_block.data() + offset, &packed, sizeof(packed));
    };

    if (value.type.base == osl::BaseType::kInt) {
      long long number = 0;
      if (authored) {
        number = scene.eval_int(shader_item, channel, 0);
      } else if (!parse_int(default_text(value.defaults), &number)) {
        return fail(err, owner + ".param." + value.name +
                              ": no authored value and no int default");
      }
      if (param.offset < 0 || param.offset + 4 > block_bytes)
        return fail(err, owner + ".param." + value.name +
                              ": manifest offset is outside the block");
      write_int(param.offset, number);
    } else if (value.type.base == osl::BaseType::kFloat) {
      double number = 0.0;
      if (authored) {
        number = scene.eval_float(shader_item, channel, 0.0);
      } else if (!parse_double(default_text(value.defaults), &number)) {
        return fail(err, owner + ".param." + value.name +
                              ": no authored value and no float default");
      }
      if (param.offset < 0 || param.offset + 4 > block_bytes)
        return fail(err, owner + ".param." + value.name +
                              ": manifest offset is outside the block");
      write_float(param.offset, number);
    } else if (value.type.base == osl::BaseType::kColor ||
               value.type.base == osl::BaseType::kPoint ||
               value.type.base == osl::BaseType::kVector ||
               value.type.base == osl::BaseType::kNormal) {
      Vec3 vector{0, 0, 0};
      if (authored) {
        vector = scene.eval_vec3(shader_item, channel, {0, 0, 0});
      } else {
        if (value.defaults.size() < 3)
          return fail(err, owner + ".param." + value.name +
                                ": no authored value and no vector default");
        double xyz[3] = {0, 0, 0};
        for (int c = 0; c < 3; ++c) {
          if (!parse_double(value.defaults[static_cast<size_t>(c)].text,
                            &xyz[c]))
            return fail(err, owner + ".param." + value.name +
                                  ": malformed vector default");
        }
        vector = {xyz[0], xyz[1], xyz[2]};
      }
      if (param.offset < 0 || param.offset + 12 > block_bytes)
        return fail(err, owner + ".param." + value.name +
                              ": manifest offset is outside the block");
      write_float(param.offset + 0, vector.x);
      write_float(param.offset + 4, vector.y);
      write_float(param.offset + 8, vector.z);
    } else {
      return fail(err, owner + ".param." + value.name + ": type '" +
                            slot_type_text(value.type.base) +
                            "' is not supported by the OSL plan");
    }
  }

  *out = std::move(record);
  return true;
}

}  // namespace tetopath
