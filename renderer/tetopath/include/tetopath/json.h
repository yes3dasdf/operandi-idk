// tetopath — tiny self-contained JSON parser + deterministic writer.
// No third-party dependency; the writer emits keys in a fixed emission order
// per node, so identical documents serialize byte-for-byte.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace tetopath::json {

struct Value;
using ValuePtr = std::shared_ptr<Value>;

struct Value {
  enum Kind { kNull, kBool, kNumber, kString, kArray, kObject } kind = kNull;
  bool b = false;
  double num = 0;
  std::string str;
  std::vector<ValuePtr> arr;
  std::vector<std::pair<std::string, ValuePtr>> obj;  // fixed order

  bool is_object() const { return kind == kObject; }
  std::string text() const { return kind == kString ? str : std::string(); }
  double number() const { return num; }
  bool boolean() const { return b; }
  bool has(const std::string& k) const {
    for (auto& e : obj) if (e.first == k) return true;
    return false;
  }
  ValuePtr at(const std::string& k) const {
    for (auto& e : obj) if (e.first == k) return e.second;
    return nullptr;
  }
  const std::string& s(const std::string& k) const {
    static const std::string empty;
    return has(k) ? at(k)->str : empty;
  }
  double d(const std::string& k) const { return has(k) ? at(k)->num : 0; }
  bool boolean_of(const std::string& k) const { return has(k) && at(k)->kind == kBool ? at(k)->b : false; }
};

// Parse returns nullptr on failure and sets *err.
ValuePtr parse(const std::string& text, std::string* err);

void write_string(const std::string& s, std::string* out);  // escaped with "
// Number writer: shortest deterministic decimal (17-significant-float trim;
// integers without fraction).
void write_number(double v, std::string* out);
std::string dump(const Value& v, int indent = -1);

}  // namespace tetopath::json
