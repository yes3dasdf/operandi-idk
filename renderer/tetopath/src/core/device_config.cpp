#include "tetopath/device_config.h"

#include <cstdio>
#include <limits>

namespace tetopath {
namespace {

constexpr std::uint8_t kMagic[4] = {'A', 'G', '2', 'D'};
constexpr std::uint8_t kVersion = 1;
constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;
constexpr std::uint64_t kMib = 1024ull * 1024ull;

bool parse_u64(const std::string& text, std::uint64_t* out) {
  if (text.empty()) return false;
  std::uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
      return false;
    value = value * 10 + digit;
  }
  *out = value;
  return true;
}

}  // namespace

std::array<std::uint8_t, DeviceConfig::kEncodedLength> DeviceConfig::encode()
    const {
  std::array<std::uint8_t, kEncodedLength> bytes{};
  bytes[0] = kMagic[0];
  bytes[1] = kMagic[1];
  bytes[2] = kMagic[2];
  bytes[3] = kMagic[3];
  bytes[4] = kVersion;
  bytes[5] = static_cast<std::uint8_t>(selection);
  const std::uint32_t index =
      selection == DeviceSelection::kSystemDefault ? 0u : device_index;
  for (int i = 0; i < 4; ++i)
    bytes[6 + i] = static_cast<std::uint8_t>((index >> (8 * i)) & 0xFFu);
  for (int i = 0; i < 8; ++i)
    bytes[10 + i] =
        static_cast<std::uint8_t>((memory_reserve_bytes >> (8 * i)) & 0xFFu);
  return bytes;
}

bool DeviceConfig::decode(const std::uint8_t* bytes, std::size_t length,
                          DeviceConfig* out) {
  if (!bytes || !out || length != kEncodedLength) return false;
  if (bytes[0] != kMagic[0] || bytes[1] != kMagic[1] ||
      bytes[2] != kMagic[2] || bytes[3] != kMagic[3])
    return false;
  if (bytes[4] != kVersion) return false;
  if (bytes[5] != static_cast<std::uint8_t>(DeviceSelection::kSystemDefault) &&
      bytes[5] != static_cast<std::uint8_t>(DeviceSelection::kIndex))
    return false;

  std::uint32_t index = 0;
  for (int i = 0; i < 4; ++i)
    index |= static_cast<std::uint32_t>(bytes[6 + i]) << (8 * i);
  std::uint64_t reserve = 0;
  for (int i = 0; i < 8; ++i)
    reserve |= static_cast<std::uint64_t>(bytes[10 + i]) << (8 * i);
  if (bytes[5] == static_cast<std::uint8_t>(DeviceSelection::kSystemDefault) &&
      index != 0)
    return false;

  DeviceConfig config;
  config.selection = static_cast<DeviceSelection>(bytes[5]);
  config.device_index = index;
  config.memory_reserve_bytes = reserve;
  *out = config;
  return true;
}

std::uint64_t DeviceConfig::fingerprint() const {
  std::uint64_t hash = kFnvOffset;
  for (std::uint8_t byte : encode()) {
    hash ^= byte;
    hash *= kFnvPrime;
  }
  return hash;
}

std::uint64_t DeviceConfig::working_set_budget(
    std::uint64_t recommended_bytes) const {
  if (recommended_bytes == 0) return 0;
  const std::uint64_t cap = recommended_bytes / 2;
  const std::uint64_t held =
      memory_reserve_bytes < cap ? memory_reserve_bytes : cap;
  return recommended_bytes - held;
}

const char* DeviceConfig::selection_name() const {
  return selection == DeviceSelection::kSystemDefault ? "systemDefault"
                                                       : "index";
}

bool parse_device_index(const std::string& text, DeviceConfig* config,
                        std::string* err) {
  if (err) err->clear();
  std::uint64_t value = 0;
  if (!config || !parse_u64(text, &value) ||
      value > std::numeric_limits<std::uint32_t>::max()) {
    if (err) *err = "--device-index must be a non-negative 32-bit integer";
    return false;
  }
  config->selection = DeviceSelection::kIndex;
  config->device_index = static_cast<std::uint32_t>(value);
  return true;
}

bool parse_memory_reserve_mib(const std::string& text, DeviceConfig* config,
                              std::string* err) {
  if (err) err->clear();
  std::uint64_t mib = 0;
  if (!config || !parse_u64(text, &mib) ||
      mib > std::numeric_limits<std::uint64_t>::max() / kMib) {
    if (err) *err = "--gpu-memory-reserve must be a non-negative MiB value";
    return false;
  }
  config->memory_reserve_bytes = mib * kMib;
  return true;
}

std::string describe_device_config(const DeviceConfig& config) {
  char fingerprint[32];
  std::snprintf(fingerprint, sizeof(fingerprint), "0x%016llx",
                static_cast<unsigned long long>(config.fingerprint()));
  return std::string("selection=") + config.selection_name() +
         " index=" + std::to_string(config.device_index) + " reserve=" +
         std::to_string(config.memory_reserve_bytes / kMib) +
         "MiB fingerprint=" + fingerprint;
}

}  // namespace tetopath
