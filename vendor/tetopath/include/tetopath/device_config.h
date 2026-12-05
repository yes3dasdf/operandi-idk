// tetopath — host-side Metal device configuration (merge slice P2/AG2).
//
// This is a configuration vocabulary, not shading math: it decides which Metal
// device the host asks for and how much of that device's recommended working
// set to keep free. Neither value reaches MSL, the uniform buffers or the
// pixel stream, so the default configuration is byte-identical to the
// historical `MTLCreateSystemDefaultDevice()` path.
//
// The descriptor is fixed-size and little-endian so it can be logged,
// fingerprinted and persisted without depending on the host ABI:
//
//   offset  bytes  field
//   0       4      magic "AG2D"
//   4       1      version (1)
//   5       1      selection (0 system default, 1 explicit index)
//   6       4      device index, unsigned LE
//   10      8      memory reserve in bytes, unsigned LE
//   18             total
//
// The default (system default, index 0, reserve 0) is canonical; a decoded
// descriptor with the system-default tag but a non-zero index is rejected.
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace tetopath {

enum class DeviceSelection : std::uint8_t {
  kSystemDefault = 0,
  kIndex = 1,
};

struct DeviceConfig {
  static constexpr std::size_t kEncodedLength = 18;

  DeviceSelection selection = DeviceSelection::kSystemDefault;
  std::uint32_t device_index = 0;  // meaningful only for kIndex
  std::uint64_t memory_reserve_bytes = 0;

  // Canonical encoding. A system-default selection always emits index 0.
  std::array<std::uint8_t, kEncodedLength> encode() const;

  // Strict decoder: exact length, magic and version, known selection tag, and
  // the canonical system-default index. Trailing bytes are rejected because the
  // input is a fixed-size array.
  static bool decode(const std::uint8_t* bytes, std::size_t length,
                     DeviceConfig* out);

  // FNV-1a 64 over encode(); the same hash family as ShaderKey.
  std::uint64_t fingerprint() const;

  // Bytes this process may use for render buffers. A reserve never takes more
  // than half of the recommended working set, so the budget always stays
  // usable; 0 means "no recommendation" and disables the budget check.
  std::uint64_t working_set_budget(std::uint64_t recommended_bytes) const;

  const char* selection_name() const;
};

// Parses the decimal CLI forms. `device_index` is an unsigned 32-bit integer;
// `reserve_mib` is unsigned MiB and must not overflow the 64-bit byte field.
bool parse_device_index(const std::string& text, DeviceConfig* config,
                        std::string* err);
bool parse_memory_reserve_mib(const std::string& text, DeviceConfig* config,
                              std::string* err);

// "selection=index index=1 reserve=512MiB fingerprint=0x..." for the info/gpu
// output. Kept stable so harnesses can grep it.
std::string describe_device_config(const DeviceConfig& config);

}  // namespace tetopath
