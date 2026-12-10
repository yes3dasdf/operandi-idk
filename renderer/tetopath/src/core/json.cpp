#include "tetopath/json.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace tetopath::json {

namespace {

struct Parser {
  const char* p;
  const char* end;
  std::string* err;

  void skip_ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p; }
  bool fail(const std::string& m) {
    if (err && err->empty()) *err = m;
    return false;
  }

  bool parse_value(ValuePtr* out, int depth) {
    if (depth > 64) return fail("too deep");
    skip_ws();
    if (p >= end) return fail("eof");
    char c = *p;
    if (c == '{') return parse_object(out, depth);
    if (c == '[') return parse_array(out, depth);
    if (c == '"') return parse_string(out);
    if (c == 't') return parse_lit(out, "true", true);
    if (c == 'f') return parse_lit(out, "false", false);
    if (c == 'n') return parse_lit_null(out);
    return parse_number(out);
  }

  bool parse_lit(ValuePtr* out, const char* lit, bool val) {
    size_t n = std::strlen(lit);
    if (end - p < (long)n || std::strncmp(p, lit, n) != 0) return fail("bad literal");
    p += n;
    ValuePtr v = std::make_shared<Value>();
    v->kind = Value::kBool;
    v->b = val;
    *out = v;
    return true;
  }
  bool parse_lit_null(ValuePtr* out) {
    if (end - p < 4 || std::strncmp(p, "null", 4) != 0) return fail("bad literal");
    p += 4;
    *out = std::make_shared<Value>();
    return true;
  }

  bool parse_string(ValuePtr* out) {
    ++p;  // opening quote
    std::string s;
    while (p < end && *p != '"') {
      if (*p == '\\') {
        ++p;
        if (p >= end) return fail("bad escape");
        switch (*p) {
          case '"': s += '"'; break;
          case '\\': s += '\\'; break;
          case '/': s += '/'; break;
          case 'n': s += '\n'; break;
          case 't': s += '\t'; break;
          case 'r': s += '\r'; break;
          case 'u': {
            if (end - p < 5) return fail("bad \\u");
            unsigned cp = 0;
            for (int i = 1; i <= 4; ++i) {
              char h = p[i];
              cp <<= 4;
              if (h >= '0' && h <= '9') cp += unsigned(h - '0');
              else if (h >= 'a' && h <= 'f') cp += unsigned(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') cp += unsigned(h - 'A' + 10);
              else return fail("bad \\u hex");
            }
            // BMP only; surrogate pairs are not needed for scene files yet.
            if (cp < 0x80) s += char(cp);
            else if (cp < 0x800) {
              s += char(0xC0 | (cp >> 6));
              s += char(0x80 | (cp & 0x3F));
            } else {
              s += char(0xE0 | (cp >> 12));
              s += char(0x80 | ((cp >> 6) & 0x3F));
              s += char(0x80 | (cp & 0x3F));
            }
            p += 4;
            break;
          }
          default: return fail("bad escape char");
        }
        ++p;
      } else {
        s += *p++;
      }
    }
    if (p >= end) return fail("unterminated string");
    ++p;  // closing quote
    ValuePtr v = std::make_shared<Value>();
    v->kind = Value::kString;
    v->str = s;
    *out = v;
    return true;
  }

  bool parse_number(ValuePtr* out) {
    const char* start = p;
    while (p < end && (*p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E' ||
                       (*p >= '0' && *p <= '9'))) ++p;
    if (p == start) return fail("bad number");
    double v = std::strtod(start, nullptr);
    ValuePtr n = std::make_shared<Value>();
    n->kind = Value::kNumber;
    n->num = v;
    *out = n;
    return true;
  }

  bool parse_array(ValuePtr* out, int depth) {
    ++p;
    ValuePtr a = std::make_shared<Value>();
    a->kind = Value::kArray;
    skip_ws();
    if (p < end && *p == ']') { ++p; *out = a; return true; }
    while (true) {
      ValuePtr e;
      if (!parse_value(&e, depth + 1)) return false;
      a->arr.push_back(e);
      skip_ws();
      if (p < end && *p == ',') { ++p; continue; }
      if (p < end && *p == ']') { ++p; *out = a; return true; }
      return fail("expected , or ]");
    }
  }

  bool parse_object(ValuePtr* out, int depth) {
    ++p;
    ValuePtr o = std::make_shared<Value>();
    o->kind = Value::kObject;
    skip_ws();
    if (p < end && *p == '}') { ++p; *out = o; return true; }
    while (true) {
      skip_ws();
      ValuePtr key;
      if (p >= end || *p != '"' || !parse_string(&key)) return fail("expected key");
      skip_ws();
      if (p >= end || *p != ':') return fail("expected :");
      ++p;
      ValuePtr e;
      if (!parse_value(&e, depth + 1)) return false;
      o->obj.emplace_back(key->str, e);
      skip_ws();
      if (p < end && *p == ',') { ++p; continue; }
      if (p < end && *p == '}') { ++p; *out = o; return true; }
      return fail("expected , or }");
    }
  }
};

void indent(std::string* out, int level) {
  out->append(1, '\n');
  for (int i = 0; i < level * 2; ++i) out->append(1, ' ');
}

void dump_at(const Value& v, int level, std::string* out) {
  switch (v.kind) {
    case Value::kNull: *out += "null"; break;
    case Value::kBool: *out += v.b ? "true" : "false"; break;
    case Value::kNumber: write_number(v.num, out); break;
    case Value::kString: write_string(v.str, out); break;
    case Value::kArray: {
      *out += '[';
      for (size_t i = 0; i < v.arr.size(); ++i) {
        if (i) *out += ',';
        indent(out, level + 1);
        dump_at(*v.arr[i], level + 1, out);
      }
      if (!v.arr.empty()) indent(out, level);
      *out += ']';
      break;
    }
    case Value::kObject: {
      *out += '{';
      for (size_t i = 0; i < v.obj.size(); ++i) {
        if (i) *out += ',';
        indent(out, level + 1);
        write_string(v.obj[i].first, out);
        *out += ": ";
        dump_at(*v.obj[i].second, level + 1, out);
      }
      if (!v.obj.empty()) indent(out, level);
      *out += '}';
      break;
    }
  }
}

}  // namespace

ValuePtr parse(const std::string& text, std::string* err) {
  Parser ps{text.data(), text.data() + text.size(), err};
  if (err) *err = "";
  ValuePtr v;
  if (!ps.parse_value(&v, 0)) return nullptr;
  return v;
}

void write_string(const std::string& s, std::string* out) {
  out->push_back('"');
  for (char c : s) {
    switch (c) {
      case '"': out->append("\\\""); break;
      case '\\': out->append("\\\\"); break;
      case '\n': out->append("\\n"); break;
      case '\t': out->append("\\t"); break;
      case '\r': out->append("\\r"); break;
      default:
        if ((unsigned char)(c) < 0x20u) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out->append(buf);
        } else {
          out->push_back(c);
        }
    }
  }
  out->push_back('"');
}

void write_number(double v, std::string* out) {
  char buf[64];
  if (v == static_cast<long long>(v) && std::fabs(v) < 1e15) {
    std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(v));
  } else {
    std::snprintf(buf, sizeof buf, "%.12g", v);
  }
  *out += buf;
}

std::string dump(const Value& v, int indent_level) {
  std::string out;
  (void)indent_level;
  dump_at(v, 0, &out);
  out.push_back('\n');
  return out;
}

}  // namespace tetopath::json
