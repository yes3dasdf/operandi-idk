// tetopath — host formatter for the OSL `printf` debug ring
// (docs/design/29-osl-gpu-compiler.md O2, docs/design/29 §3).
//
// The GPU stores raw scalar slots, not text. This formatter walks the emitter's
// expanded format string and reconstructs each conversion for the host libc, so
// the output is exactly what the reference `printf` would produce for the same
// format/data after OSL's coercion and aggregate expansion. Invalid records or
// metadata fail by name; a diagnostic must not silently print a wrong line.
#include "tetopath/osl_print.h"

#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace tetopath {
namespace {

float float_from_bits(uint32_t bits) {
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

bool append_formatted(std::string* out, const char* spec, ...) {
  // `vsnprintf` is not needed because every call site below passes exactly one
  // typed value; the two-step size/format dance keeps long widths safe.
  va_list args;
  va_start(args, spec);
  va_list copy;
  va_copy(copy, args);
  const int needed = std::vsnprintf(nullptr, 0, spec, copy);
  va_end(copy);
  va_end(args);
  if (needed < 0) return false;
  std::string buffer(size_t(needed) + 1, '\0');
  va_start(args, spec);
  const int written =
      std::vsnprintf(buffer.data(), buffer.size(), spec, args);
  va_end(args);
  if (written < 0) return false;
  buffer.resize(size_t(written));
  *out += buffer;
  return true;
}

bool fail(std::string* err, const std::string& message) {
  if (err) *err = message;
  return false;
}

// Parse a conversion starting at `percent` (which points at '%'). On success,
// `*conversion` is the conversion letter, `*body` is the text between '%' and
// the letter (flags/width/precision/length), and `*next` is one past the
// letter. `%%` is handled by the caller.
bool parse_conversion(const std::string& format, size_t percent,
                      std::string* body, char* conversion, size_t* next,
                      std::string* err) {
  size_t i = percent + 1;
  const size_t body_start = i;
  while (i < format.size()) {
    const char c = format[i];
    const bool conversion_char =
        std::strchr("csdiouxXeEfFgGaA", c) != nullptr ||
        std::strchr("mnvp", c) != nullptr;
    if (conversion_char) {
      *conversion = c;
      *body = format.substr(body_start, i - body_start);
      *next = i + 1;
      if (c == 'n' || c == 'p' || c == 'v' || c == 'm') {
        return fail(err, std::string("printf conversion '%") + c +
                             "' is not in the debug-ring slice");
      }
      if (c == 'c') {
        return fail(err,
                    "printf conversion '%c' is not in the debug-ring slice "
                    "(use %d for the character code)");
      }
      return true;
    }
    // Anything else (flags, width, precision, length modifiers) belongs to the
    // conversion body. A '*' width would need an extra runtime argument, which
    // the reference formatter also does not support for shader printf.
    if (c == '*')
      return fail(err, "printf '*' width/precision is not in the debug-ring "
                       "slice (dynamic width would consume an extra argument)");
    ++i;
  }
  return fail(err, "printf format string ends inside a conversion");
}

// Strip a C length modifier from a conversion body; the host formatter supplies
// its own (`ll` for integers) so the stored slot width is always explicit.
std::string strip_length(const std::string& body) {
  std::string out = body;
  while (!out.empty()) {
    const char c = out.back();
    if (c == 'h' || c == 'l' || c == 'j' || c == 'z' || c == 't' || c == 'L') {
      out.pop_back();
      continue;
    }
    break;
  }
  return out;
}

}  // namespace

bool format_osl_print_record(const OslPrintRingValues& ring, uint32_t index,
                             const std::vector<OslPrintSite>& sites,
                             std::string* out, std::string* err) {
  if (!out) return fail(err, "osl printf: output pointer is null");
  if (index >= kOslPrintRingCapacity)
    return fail(err, "osl printf: record index is outside the ring");
  const OslPrintRecordValues& record = ring.records[index];
  if (record.site >= sites.size())
    return fail(err, "osl printf: record " + std::to_string(index) +
                         " names site " + std::to_string(record.site) +
                         ", but the artifact has " +
                         std::to_string(sites.size()) + " site(s)");
  if (record.count > kOslPrintMaxArgs)
    return fail(err, "osl printf: record " + std::to_string(index) +
                         " carries " + std::to_string(record.count) +
                         " scalar slots, above the cap");

  const OslPrintSite& site = sites[record.site];
  out->clear();
  size_t arg_index = 0;
  size_t slot_index = 0;
  for (size_t i = 0; i < site.format.size();) {
    const char c = site.format[i];
    if (c != '%') {
      out->push_back(c);
      ++i;
      continue;
    }
    if (i + 1 < site.format.size() && site.format[i + 1] == '%') {
      out->push_back('%');
      i += 2;
      continue;
    }
    std::string body;
    char conversion = 0;
    size_t next = 0;
    if (!parse_conversion(site.format, i, &body, &conversion, &next, err))
      return false;
    i = next;
    if (arg_index >= site.args.size())
      return fail(err, "osl printf: site " + std::to_string(record.site) +
                           " format expects argument " +
                           std::to_string(arg_index + 1) +
                           ", but the artifact records " +
                           std::to_string(site.args.size()));
    const OslPrintArg& arg = site.args[arg_index++];
    const std::string clean_body = strip_length(body);

    switch (arg.kind) {
      case OslPrintArg::Kind::kString: {
        if (conversion != 's')
          return fail(err, "osl printf: site " + std::to_string(record.site) +
                               " has a string argument with a non-string "
                               "conversion");
        const std::string spec = "%" + clean_body + "s";
        if (!append_formatted(out, spec.c_str(), arg.text.c_str()))
          return fail(err, "osl printf: could not format a string slot");
        break;
      }
      case OslPrintArg::Kind::kInt: {
        if (slot_index >= record.count)
          return fail(err, "osl printf: record " +
                               std::to_string(index) +
                               " is missing an integer slot");
        if (conversion != 'd' && conversion != 'i' && conversion != 'o' &&
            conversion != 'u' && conversion != 'x' && conversion != 'X')
          return fail(err, "osl printf: site " + std::to_string(record.site) +
                               " has an integer argument with a non-integer "
                               "conversion");
        const uint32_t raw = record.values[slot_index++];
        const std::string spec =
            "%" + clean_body + "ll" + std::string(1, conversion);
        if (conversion == 'd' || conversion == 'i') {
          const long long value = static_cast<long long>(
              static_cast<int32_t>(raw));
          if (!append_formatted(out, spec.c_str(), value))
            return fail(err, "osl printf: could not format an integer slot");
        } else {
          const unsigned long long value =
              static_cast<unsigned long long>(raw);
          if (!append_formatted(out, spec.c_str(), value))
            return fail(err, "osl printf: could not format an integer slot");
        }
        break;
      }
      case OslPrintArg::Kind::kFloat: {
        if (slot_index >= record.count)
          return fail(err, "osl printf: record " + std::to_string(index) +
                               " is missing a float slot");
        if (conversion != 'f' && conversion != 'e' && conversion != 'E' &&
            conversion != 'g' && conversion != 'G' && conversion != 'a' &&
            conversion != 'A')
          return fail(err, "osl printf: site " + std::to_string(record.site) +
                               " has a float argument with a non-float "
                               "conversion");
        const double value =
            double(float_from_bits(record.values[slot_index++]));
        const std::string spec = "%" + clean_body + std::string(1, conversion);
        if (!append_formatted(out, spec.c_str(), value))
          return fail(err, "osl printf: could not format a float slot");
        break;
      }
    }
  }
  if (arg_index != site.args.size())
    return fail(err, "osl printf: site " + std::to_string(record.site) +
                         " has " + std::to_string(site.args.size()) +
                         " metadata entries but the format uses " +
                         std::to_string(arg_index));
  if (slot_index != record.count)
    return fail(err, "osl printf: record " + std::to_string(index) +
                         " carries " + std::to_string(record.count) +
                         " slots but the site metadata consumes " +
                         std::to_string(slot_index));
  return true;
}

bool format_osl_print_ring(const OslPrintRingValues& ring,
                           const std::vector<OslPrintSite>& sites,
                           std::vector<std::string>* lines, uint32_t* overflow,
                           std::string* err) {
  if (overflow) *overflow = ring.overflow;
  if (lines) lines->clear();
  const uint32_t committed =
      ring.head < kOslPrintRingCapacity ? ring.head : kOslPrintRingCapacity;
  for (uint32_t i = 0; i < committed; ++i) {
    std::string line;
    if (!format_osl_print_record(ring, i, sites, &line, err)) return false;
    if (lines) lines->push_back(std::move(line));
  }
  return true;
}

}  // namespace tetopath
