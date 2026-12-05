// tetopath -- nested node catalog reader (docs/design/45).
//
// The catalog is deliberately small XML, so the core does not take a new
// third-party dependency for it. The parser here is strict: it accepts the
// element/attribute subset the catalog uses, decodes the five XML entities,
// rejects mismatched tags, and reports the line where parsing stopped.
#include "tetopath/node_catalog.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace tetopath {
namespace {

struct Xml_attribute {
  std::string name;
  std::string value;
};

struct Xml_element {
  std::string name;
  std::vector<Xml_attribute> attributes;
  std::vector<Xml_element> children;
  std::string text;
  int line = 0;
};

int line_at(const std::string& text, size_t offset) {
  int line = 1;
  for (size_t i = 0; i < offset && i < text.size(); ++i) {
    if (text[i] == '\n') ++line;
  }
  return line;
}

void set_error(std::string* err, const std::string& text, size_t offset,
               const std::string& what) {
  if (err) {
    *err = "line " + std::to_string(line_at(text, offset)) + ": " + what;
  }
}

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool is_name_start(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == ':';
}

bool is_name_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':' ||
         c == '-' || c == '.';
}

std::string decode_entities(const std::string& in, std::string* err,
                            const std::string& text, size_t offset) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] != '&') {
      out.push_back(in[i]);
      continue;
    }
    const size_t semi = in.find(';', i + 1);
    if (semi == std::string::npos) {
      set_error(err, text, offset + i, "unterminated XML entity");
      return {};
    }
    const std::string entity = in.substr(i + 1, semi - i - 1);
    if (entity == "amp") {
      out.push_back('&');
    } else if (entity == "lt") {
      out.push_back('<');
    } else if (entity == "gt") {
      out.push_back('>');
    } else if (entity == "quot") {
      out.push_back('"');
    } else if (entity == "apos") {
      out.push_back('\'');
    } else if (!entity.empty() && entity[0] == '#') {
      unsigned long code = 0;
      try {
        code = (entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X'))
                   ? std::stoul(entity.substr(2), nullptr, 16)
                   : std::stoul(entity.substr(1), nullptr, 10);
      } catch (...) {
        set_error(err, text, offset + i, "malformed numeric XML entity");
        return {};
      }
      if (code == 0 || code > 0x10ffff) {
        set_error(err, text, offset + i, "numeric XML entity out of range");
        return {};
      }
      // The catalog only carries UTF-8 text; encode the code point.
      if (code <= 0x7f) {
        out.push_back(static_cast<char>(code));
      } else if (code <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
      } else if (code <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
      } else {
        out.push_back(static_cast<char>(0xf0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
      }
    } else {
      set_error(err, text, offset + i, "unknown XML entity &" + entity + ";");
      return {};
    }
    i = semi;
  }
  return out;
}

class Xml_parser {
 public:
  Xml_parser(const std::string& text, std::string* err) : text_{text}, err_{err} {}

  bool parse(Xml_element* root) {
    // UTF-8 BOM.
    if (text_.size() >= 3 && static_cast<unsigned char>(text_[0]) == 0xef &&
        static_cast<unsigned char>(text_[1]) == 0xbb &&
        static_cast<unsigned char>(text_[2]) == 0xbf) {
      pos_ = 3;
    }
    skip_misc();
    if (pos_ >= text_.size()) {
      fail("empty XML document");
      return false;
    }
    if (!parse_element(root)) return false;
    skip_misc();
    if (pos_ != text_.size()) {
      fail("trailing content after the root element");
      return false;
    }
    return true;
  }

 private:
  void fail(const std::string& what) {
    if (err_) *err_ = "line " + std::to_string(line_at(text_, pos_)) + ": " + what;
  }

  void skip_space() {
    while (pos_ < text_.size() && is_space(text_[pos_])) ++pos_;
  }

  bool consume(const char* token) {
    const size_t n = std::char_traits<char>::length(token);
    if (text_.compare(pos_, n, token) != 0) return false;
    pos_ += n;
    return true;
  }

  // Comments, processing instructions, and a simple DOCTYPE are skipped
  // between elements. A DOCTYPE with an internal subset is not needed by the
  // catalog and is rejected rather than half-parsed.
  bool skip_misc() {
    for (;;) {
      skip_space();
      if (consume("<!--")) {
        const size_t end = text_.find("-->", pos_);
        if (end == std::string::npos) {
          fail("unterminated XML comment");
          return false;
        }
        pos_ = end + 3;
        continue;
      }
      if (consume("<?")) {
        const size_t end = text_.find("?>", pos_);
        if (end == std::string::npos) {
          fail("unterminated XML processing instruction");
          return false;
        }
        pos_ = end + 2;
        continue;
      }
      if (consume("<!DOCTYPE")) {
        const size_t end = text_.find('>', pos_);
        if (end == std::string::npos || text_.find('[', pos_) < end) {
          fail("unsupported DOCTYPE declaration");
          return false;
        }
        pos_ = end + 1;
        continue;
      }
      return true;
    }
  }

  bool parse_name(std::string* out) {
    if (pos_ >= text_.size() || !is_name_start(text_[pos_])) {
      fail("expected an XML name");
      return false;
    }
    const size_t start = pos_;
    ++pos_;
    while (pos_ < text_.size() && is_name_char(text_[pos_])) ++pos_;
    *out = text_.substr(start, pos_ - start);
    return true;
  }

  bool parse_attributes(Xml_element* element) {
    for (;;) {
      skip_space();
      if (pos_ >= text_.size()) {
        fail("unterminated start tag");
        return false;
      }
      if (text_[pos_] == '>' || text_[pos_] == '/') return true;
      Xml_attribute attribute;
      if (!parse_name(&attribute.name)) return false;
      skip_space();
      if (pos_ >= text_.size() || text_[pos_] != '=') {
        fail("expected '=' after attribute '" + attribute.name + "'");
        return false;
      }
      ++pos_;
      skip_space();
      if (pos_ >= text_.size() || (text_[pos_] != '"' && text_[pos_] != '\'')) {
        fail("expected a quoted value for attribute '" + attribute.name + "'");
        return false;
      }
      const char quote = text_[pos_++];
      const size_t start = pos_;
      while (pos_ < text_.size() && text_[pos_] != quote) ++pos_;
      if (pos_ >= text_.size()) {
        fail("unterminated value for attribute '" + attribute.name + "'");
        return false;
      }
      const std::string raw = text_.substr(start, pos_ - start);
      ++pos_;
      attribute.value = decode_entities(raw, err_, text_, start);
      if (err_ && !err_->empty()) return false;
      for (const Xml_attribute& existing : element->attributes) {
        if (existing.name == attribute.name) {
          fail("duplicate attribute '" + attribute.name + "'");
          return false;
        }
      }
      element->attributes.push_back(std::move(attribute));
    }
  }

  bool parse_element(Xml_element* element) {
    if (pos_ >= text_.size() || text_[pos_] != '<') {
      fail("expected '<'");
      return false;
    }
    element->line = line_at(text_, pos_);
    ++pos_;
    if (!parse_name(&element->name)) return false;
    if (!parse_attributes(element)) return false;
    if (consume("/>")) return true;
    if (!consume(">")) {
      fail("expected '>' or '/>'");
      return false;
    }

    for (;;) {
      if (pos_ >= text_.size()) {
        fail("unterminated element <" + element->name + ">");
        return false;
      }
      if (consume("</")) {
        std::string closing;
        if (!parse_name(&closing)) return false;
        if (closing != element->name) {
          fail("expected </" + element->name + "> but found </" + closing + ">");
          return false;
        }
        skip_space();
        if (!consume(">")) {
          fail("expected '>' after closing tag");
          return false;
        }
        return true;
      }
      if (text_[pos_] == '<') {
        if (!skip_misc()) return false;
        if (pos_ >= text_.size()) {
          fail("unterminated element <" + element->name + ">");
          return false;
        }
        if (text_[pos_] == '<' && text_.compare(pos_, 2, "</") != 0) {
          Xml_element child;
          if (!parse_element(&child)) return false;
          element->children.push_back(std::move(child));
        }
        continue;
      }
      const size_t start = pos_;
      while (pos_ < text_.size() && text_[pos_] != '<') ++pos_;
      const std::string raw = text_.substr(start, pos_ - start);
      const std::string decoded = decode_entities(raw, err_, text_, start);
      if (err_ && !err_->empty()) return false;
      element->text += decoded;
    }
  }

  const std::string& text_;
  std::string* err_;
  size_t pos_ = 0;
};

const std::string* attribute(const Xml_element& element, const char* name) {
  for (const Xml_attribute& attribute : element.attributes) {
    if (attribute.name == name) return &attribute.value;
  }
  return nullptr;
}

std::string attribute_or(const Xml_element& element, const char* name,
                         const std::string& fallback = {}) {
  const std::string* value = attribute(element, name);
  return value ? *value : fallback;
}

int attribute_int(const Xml_element& element, const char* name, int fallback,
                  bool* ok) {
  const std::string* value = attribute(element, name);
  if (!value) {
    *ok = true;
    return fallback;
  }
  try {
    size_t used = 0;
    const int parsed = std::stoi(*value, &used, 10);
    *ok = (used == value->size());
    return parsed;
  } catch (...) {
    *ok = false;
    return fallback;
  }
}

bool attribute_bool(const Xml_element& element, const char* name, bool fallback,
                    bool* ok) {
  const std::string* value = attribute(element, name);
  if (!value) {
    *ok = true;
    return fallback;
  }
  if (*value == "true" || *value == "1") {
    *ok = true;
    return true;
  }
  if (*value == "false" || *value == "0") {
    *ok = true;
    return false;
  }
  *ok = false;
  return fallback;
}

bool parse_triplet(const std::string& text, double out[3]) {
  std::string normalized = text;
  std::replace(normalized.begin(), normalized.end(), ',', ' ');
  std::istringstream stream{normalized};
  for (int i = 0; i < 3; ++i) {
    if (!(stream >> out[i])) return false;
  }
  std::string extra;
  return !(stream >> extra);
}

bool parse_channel(const Xml_element& element, NodeTemplateChannel* out,
                   std::string* err) {
  out->name = attribute_or(element, "name");
  const std::string type = attribute_or(element, "type");
  const std::string value = attribute_or(element, "value");
  if (out->name.empty()) {
    if (err) *err = "channel has no name";
    return false;
  }
  if (type.empty()) {
    if (err) *err = "channel '" + out->name + "' has no type";
    return false;
  }
  Channel channel;
  auto parse_number = [&](double* target) {
    try {
      size_t used = 0;
      *target = std::stod(value, &used);
      return used == value.size();
    } catch (...) {
      return false;
    }
  };
  if (type == "bool") {
    if (value == "true" || value == "1") {
      channel.type = Channel::kBool;
      channel.b = true;
    } else if (value == "false" || value == "0") {
      channel.type = Channel::kBool;
      channel.b = false;
    } else {
      if (err) *err = "channel '" + out->name + "' bool value must be true/false";
      return false;
    }
  } else if (type == "int") {
    try {
      size_t used = 0;
      channel.type = Channel::kInt;
      channel.i = std::stoll(value, &used);
      if (used != value.size()) throw std::invalid_argument{"tail"};
    } catch (...) {
      if (err) *err = "channel '" + out->name + "' has a malformed int value";
      return false;
    }
  } else if (type == "float") {
    channel.type = Channel::kFloat;
    if (!parse_number(&channel.f)) {
      if (err) *err = "channel '" + out->name + "' has a malformed float value";
      return false;
    }
  } else if (type == "percent") {
    channel.type = Channel::kPercent;
    if (!parse_number(&channel.f)) {
      if (err) *err = "channel '" + out->name + "' has a malformed percent value";
      return false;
    }
  } else if (type == "string") {
    channel.type = Channel::kString;
    channel.s = value;
  } else if (type == "color" || type == "vec3") {
    double rgb[3] = {0.0, 0.0, 0.0};
    std::string triplet = value;
    if (triplet.empty()) {
      triplet = attribute_or(element, "r") + " " + attribute_or(element, "g") + " " +
                attribute_or(element, "b");
    }
    if (!parse_triplet(triplet, rgb)) {
      if (err) *err = "channel '" + out->name + "' needs three " + type + " numbers";
      return false;
    }
    channel.type = (type == "color") ? Channel::kColor : Channel::kVec3;
    channel.v = Vec3{rgb[0], rgb[1], rgb[2]};
  } else {
    if (err) *err = "channel '" + out->name + "' has unknown type '" + type + "'";
    return false;
  }
  out->value = channel;
  return true;
}

bool parse_template(const Xml_element& element, NodeTemplate* out,
                    std::string* err) {
  out->local_id = attribute_or(element, "id");
  out->type = attribute_or(element, "type");
  out->name = attribute_or(element, "name");
  if (out->local_id.empty()) {
    if (err) *err = "<node> has no id";
    return false;
  }
  if (out->type.empty()) {
    if (err) *err = "<node id=\"" + out->local_id + "\"> has no type";
    return false;
  }
  if (out->name.empty()) out->name = out->type;
  bool ok = true;
  out->enabled = attribute_bool(element, "enabled", true, &ok);
  if (!ok) {
    if (err) *err = "<node id=\"" + out->local_id + "\"> enabled must be true/false";
    return false;
  }
  out->reason = attribute_or(element, "reason");
  for (const Xml_element& child : element.children) {
    if (child.name == "channel") {
      NodeTemplateChannel channel;
      if (!parse_channel(child, &channel, err)) return false;
      out->channels.push_back(std::move(channel));
    } else {
      if (err) *err = "unknown element <" + child.name + "> under <node>";
      return false;
    }
  }
  return true;
}

bool parse_link(const Xml_element& element, NodeLinkTemplate* out,
                std::string* err) {
  out->from = attribute_or(element, "from");
  out->to = attribute_or(element, "to");
  out->from_channel = attribute_or(element, "from-channel", "output");
  out->to_channel = attribute_or(element, "to-channel");
  if (out->from.empty() || out->to.empty() || out->to_channel.empty()) {
    if (err) *err = "<link> needs from, to, and to-channel";
    return false;
  }
  return true;
}

bool parse_entry(const Xml_element& element, NodeCatalogEntry* out,
                 std::string* err) {
  out->id = attribute_or(element, "id");
  out->label = attribute_or(element, "label");
  if (out->id.empty()) {
    if (err) *err = "<entry> has no id";
    return false;
  }
  if (out->label.empty()) {
    if (err) *err = "<entry id=\"" + out->id + "\"> has no label";
    return false;
  }
  bool ok = true;
  out->enabled = attribute_bool(element, "enabled", true, &ok);
  if (!ok) {
    if (err) *err = "<entry id=\"" + out->id + "\"> enabled must be true/false";
    return false;
  }
  out->reason = attribute_or(element, "reason");
  out->command = attribute_or(element, "command");
  out->accept = attribute_or(element, "accept");
  out->source = attribute_or(element, "source");
  out->subdivision_level = attribute_int(element, "subdivision", 0, &ok);
  if (!ok || out->subdivision_level < 0 || out->subdivision_level > 8) {
    if (err) *err = "<entry id=\"" + out->id + "\"> subdivision must be 0..8";
    return false;
  }
  out->smooth_shading = attribute_bool(element, "smooth", true, &ok);
  if (!ok) {
    if (err) *err = "<entry id=\"" + out->id + "\"> smooth must be true/false";
    return false;
  }

  std::set<std::string> local_ids;
  for (const Xml_element& child : element.children) {
    if (child.name == "node") {
      NodeTemplate node;
      if (!parse_template(child, &node, err)) return false;
      if (!local_ids.insert(node.local_id).second) {
        if (err) {
          *err = "<entry id=\"" + out->id + "\"> repeats node id \"" +
                 node.local_id + "\"";
        }
        return false;
      }
      out->nodes.push_back(std::move(node));
    } else if (child.name == "link") {
      NodeLinkTemplate link;
      if (!parse_link(child, &link, err)) return false;
      out->links.push_back(std::move(link));
    } else {
      if (err) *err = "unknown element <" + child.name + "> under <entry>";
      return false;
    }
  }
  // A disabled entry is a vocabulary placeholder (an Spectral/Procedural family the
  // renderer cannot evaluate yet). It needs a label and a reason, not nodes.
  if (out->enabled && out->nodes.empty() && out->command.empty()) {
    if (err) {
      *err = "<entry id=\"" + out->id +
             "\"> has neither nodes nor a command";
    }
    return false;
  }
  for (const NodeLinkTemplate& link : out->links) {
    if (!local_ids.count(link.from) || !local_ids.count(link.to)) {
      if (err) {
        *err = "<entry id=\"" + out->id + "\"> link endpoint does not exist";
      }
      return false;
    }
  }
  return true;
}

bool parse_group(const Xml_element& element, NodeCatalogGroup* out,
                 std::set<std::string>* entry_ids,
                 std::set<std::string>* group_ids, std::string* err) {
  out->id = attribute_or(element, "id");
  out->label = attribute_or(element, "label");
  if (!out->id.empty() && !group_ids->insert(out->id).second) {
    if (err) *err = "duplicate group id \"" + out->id + "\"";
    return false;
  }
  if (out->label.empty()) out->label = out->id;
  for (const Xml_element& child : element.children) {
    if (child.name == "group") {
      NodeCatalogGroup group;
      if (!parse_group(child, &group, entry_ids, group_ids, err)) return false;
      out->groups.push_back(std::move(group));
    } else if (child.name == "entry" || child.name == "chain") {
      NodeCatalogEntry entry;
      if (!parse_entry(child, &entry, err)) return false;
      if (!entry_ids->insert(entry.id).second) {
        if (err) *err = "duplicate entry id \"" + entry.id + "\"";
        return false;
      }
      out->entries.push_back(std::move(entry));
    } else {
      if (err) *err = "unknown element <" + child.name + "> under <group>";
      return false;
    }
  }
  return true;
}

// -- deterministic writer (tests and export) ---------------------------------

std::string escape(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

void write_channel(std::ostringstream& out, const NodeTemplateChannel& channel) {
  out << "      <channel name=\"" << escape(channel.name) << "\" type=\"";
  switch (channel.value.type) {
    case Channel::kBool:
      out << "bool\" value=\"" << (channel.value.b ? "true" : "false") << "\"/>\n";
      return;
    case Channel::kInt:
      out << "int\" value=\"" << channel.value.i << "\"/>\n";
      return;
    case Channel::kFloat:
      out << "float\" value=\"" << channel.value.f << "\"/>\n";
      return;
    case Channel::kPercent:
      out << "percent\" value=\"" << channel.value.f << "\"/>\n";
      return;
    case Channel::kString:
      out << "string\" value=\"" << escape(channel.value.s) << "\"/>\n";
      return;
    case Channel::kColor:
      out << "color\" value=\"" << channel.value.v.x << " " << channel.value.v.y
          << " " << channel.value.v.z << "\"/>\n";
      return;
    case Channel::kVec3:
      out << "vec3\" value=\"" << channel.value.v.x << " " << channel.value.v.y
          << " " << channel.value.v.z << "\"/>\n";
      return;
    case Channel::kNull:
      out << "string\" value=\"\"/>\n";
      return;
  }
}

void write_entry(std::ostringstream& out, const NodeCatalogEntry& entry) {
  out << "    <entry id=\"" << escape(entry.id) << "\" label=\""
      << escape(entry.label) << "\"";
  if (!entry.enabled) out << " enabled=\"false\"";
  if (!entry.reason.empty()) out << " reason=\"" << escape(entry.reason) << "\"";
  if (!entry.command.empty()) out << " command=\"" << escape(entry.command) << "\"";
  if (!entry.accept.empty()) out << " accept=\"" << escape(entry.accept) << "\"";
  if (!entry.source.empty()) out << " source=\"" << escape(entry.source) << "\"";
  if (entry.subdivision_level != 0) {
    out << " subdivision=\"" << entry.subdivision_level << "\"";
  }
  if (!entry.smooth_shading) out << " smooth=\"false\"";
  if (entry.nodes.empty() && entry.links.empty()) {
    out << "/>\n";
    return;
  }
  out << ">\n";
  for (const NodeTemplate& node : entry.nodes) {
    out << "      <node id=\"" << escape(node.local_id) << "\" type=\""
        << escape(node.type) << "\" name=\"" << escape(node.name) << "\"";
    if (!node.enabled) out << " enabled=\"false\"";
    if (!node.reason.empty()) out << " reason=\"" << escape(node.reason) << "\"";
    if (node.channels.empty()) {
      out << "/>\n";
      continue;
    }
    out << ">\n";
    for (const NodeTemplateChannel& channel : node.channels) {
      write_channel(out, channel);
    }
    out << "      </node>\n";
  }
  for (const NodeLinkTemplate& link : entry.links) {
    out << "      <link from=\"" << escape(link.from) << "\" from-channel=\""
        << escape(link.from_channel) << "\" to=\"" << escape(link.to)
        << "\" to-channel=\"" << escape(link.to_channel) << "\"/>\n";
  }
  out << "    </entry>\n";
}

void write_group(std::ostringstream& out, const NodeCatalogGroup& group) {
  out << "  <group id=\"" << escape(group.id) << "\" label=\""
      << escape(group.label) << "\">\n";
  for (const NodeCatalogGroup& child : group.groups) {
    write_group(out, child);
  }
  for (const NodeCatalogEntry& entry : group.entries) {
    write_entry(out, entry);
  }
  out << "  </group>\n";
}

}  // namespace

bool NodeCatalog::parse_from_text(const std::string& text, std::string* err) {
  if (err) err->clear();
  Xml_parser parser{text, err};
  Xml_element root;
  if (!parser.parse(&root)) return false;
  if (root.name != "node-catalog") {
    if (err) *err = "line " + std::to_string(root.line) + ": expected <node-catalog>";
    return false;
  }
  const std::string format = attribute_or(root, "format");
  if (format != kNodeCatalogFormat) {
    if (err) {
      *err = "line " + std::to_string(root.line) + ": wrong format \"" + format + "\"";
    }
    return false;
  }
  bool ok = true;
  const int version = attribute_int(root, "version", 0, &ok);
  if (!ok || version != kNodeCatalogVersion) {
    if (err) {
      *err = "line " + std::to_string(root.line) + ": unsupported catalog version";
    }
    return false;
  }

  NodeCatalog parsed;
  parsed.format = format;
  parsed.version = version;
  parsed.root.id.clear();
  parsed.root.label = attribute_or(root, "label", "Add Node");
  std::set<std::string> entry_ids;
  std::set<std::string> group_ids;
  for (const Xml_element& child : root.children) {
    if (child.name == "group") {
      NodeCatalogGroup group;
      if (!parse_group(child, &group, &entry_ids, &group_ids, err)) {
        if (err) {
          *err = "line " + std::to_string(child.line) + ": " + *err;
        }
        return false;
      }
      parsed.root.groups.push_back(std::move(group));
    } else {
      if (err) {
        *err = "line " + std::to_string(child.line) +
               ": only <group> is allowed under <node-catalog>";
      }
      return false;
    }
  }
  if (parsed.root.groups.empty()) {
    if (err) *err = "catalog has no groups";
    return false;
  }
  *this = std::move(parsed);
  return true;
}

std::string NodeCatalog::dump_to_text() const {
  std::ostringstream out;
  out << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
  out << "<node-catalog format=\"" << escape(kNodeCatalogFormat) << "\" version=\""
      << kNodeCatalogVersion << "\" label=\"" << escape(root.label) << "\">\n";
  for (const NodeCatalogGroup& group : root.groups) {
    write_group(out, group);
  }
  out << "</node-catalog>\n";
  return out.str();
}

const NodeCatalogEntry* NodeCatalog::find(const std::string& id) const {
  const NodeCatalogEntry* found = nullptr;
  const auto visit = [&](const auto& self, const NodeCatalogGroup& group) -> void {
    for (const NodeCatalogEntry& entry : group.entries) {
      if (entry.id == id) {
        found = &entry;
        return;
      }
    }
    for (const NodeCatalogGroup& child : group.groups) {
      self(self, child);
      if (found != nullptr) return;
    }
  };
  visit(visit, root);
  return found;
}

size_t NodeCatalog::entry_count() const {
  size_t count = 0;
  const auto visit = [&](const auto& self, const NodeCatalogGroup& group) -> void {
    count += group.entries.size();
    for (const NodeCatalogGroup& child : group.groups) {
      self(self, child);
    }
  };
  visit(visit, root);
  return count;
}

bool load_node_catalog_file(const std::string& path, NodeCatalog* out,
                            std::string* err) {
  if (!out) {
    if (err) *err = "no catalog output";
    return false;
  }
  std::ifstream file{path, std::ios::binary};
  if (!file) {
    if (err) *err = "cannot open node catalog: " + path;
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  NodeCatalog parsed;
  if (!parsed.parse_from_text(buffer.str(), err)) {
    if (err && !err->empty()) *err = path + ": " + *err;
    return false;
  }
  *out = std::move(parsed);
  return true;
}

}  // namespace tetopath
