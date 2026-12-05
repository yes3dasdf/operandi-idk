// tetopath — AG2 host device-configuration gate (merge slice P2/M2).
//
// Pins the 18-byte descriptor, the strict decoder and the FNV-1a
// fingerprint. Nothing here touches Metal: the descriptor is host-only and the
// default path stays byte-identical.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "tetopath/device_config.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

constexpr std::uint64_t kMib = 1024ull * 1024ull;

std::uint64_t fnv1a(const std::uint8_t* bytes, std::size_t n) {
  std::uint64_t h = 1469598103934665603ull;
  for (std::size_t i = 0; i < n; ++i) {
    h ^= bytes[i];
    h *= 1099511628211ull;
  }
  return h;
}

}  // namespace

int main() {
  // Canonical default: "AG2D", version 1, systemDefault, zero index/reserve.
  {
    DeviceConfig def;
    const auto bytes = def.encode();
    const std::uint8_t expected[18] = {0x41, 0x47, 0x32, 0x44, 0x01, 0x00,
                                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    ok(bytes.size() == DeviceConfig::kEncodedLength, "encoded length is 18");
    ok(std::memcmp(bytes.data(), expected, sizeof(expected)) == 0,
       "default encoding is canonical");
    ok(def.fingerprint() == 0x8145e361b5ab0f74ull,
       "default fingerprint pinned");
    ok(def.fingerprint() == fnv1a(bytes.data(), bytes.size()),
       "fingerprint is FNV-1a over the encoding");
    ok(std::string(def.selection_name()) == "systemDefault",
       "default selection name");
    ok(def.working_set_budget(0) == 0, "zero recommendation has no budget");
    ok(def.working_set_budget(1000) == 1000,
       "zero reserve keeps the whole recommendation");
  }

  // Explicit index + reserve, pinned byte for byte.
  {
    DeviceConfig cfg;
    std::string err;
    ok(parse_device_index("2", &cfg, &err), "parse device index");
    ok(err.empty(), "device index error empty");
    ok(cfg.selection == DeviceSelection::kIndex, "selection becomes index");
    ok(cfg.device_index == 2, "device index value");
    ok(parse_memory_reserve_mib("512", &cfg, &err), "parse reserve MiB");
    ok(cfg.memory_reserve_bytes == 512 * kMib, "reserve is bytes");
    const auto bytes = cfg.encode();
    const std::uint8_t expected[18] = {0x41, 0x47, 0x32, 0x44, 0x01, 0x01,
                                       0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
                                       0x00, 0x20, 0x00, 0x00, 0x00, 0x00};
    ok(std::memcmp(bytes.data(), expected, sizeof(expected)) == 0,
       "index/reserve encoding pinned");
    ok(cfg.fingerprint() == 0x90d3d14ba28ba675ull,
       "index/reserve fingerprint pinned");

    DeviceConfig decoded;
    ok(DeviceConfig::decode(bytes.data(), bytes.size(), &decoded),
       "encoded config decodes");
    ok(decoded.selection == cfg.selection && decoded.device_index == 2 &&
           decoded.memory_reserve_bytes == 512 * kMib,
       "decoded fields round-trip");
    ok(decoded.fingerprint() == cfg.fingerprint(), "fingerprint round-trips");
  }

  // A reserve is capped at half the recommendation, not subtracted blindly.
  {
    DeviceConfig cfg;
    std::string err;
    ok(parse_memory_reserve_mib("999999", &cfg, &err), "large reserve parses");
    ok(cfg.working_set_budget(1000) == 500,
       "reserve beyond half clamps to half");
    ok(cfg.working_set_budget(4096) == 2048, "half cap on even budget");
  }

  // Strict decoder: every malformed shape is a refusal.
  {
    DeviceConfig def;
    const auto good = def.encode();
    DeviceConfig out;

    auto rejected = [&](const std::uint8_t* bytes, std::size_t n) {
      return !DeviceConfig::decode(bytes, n, &out);
    };

    auto bad = good;
    bad[0] = 0x00;
    ok(rejected(bad.data(), bad.size()), "bad magic rejected");

    bad = good;
    bad[4] = 0x02;
    ok(rejected(bad.data(), bad.size()), "unknown version rejected");

    bad = good;
    bad[5] = 0x02;
    ok(rejected(bad.data(), bad.size()), "unknown selection rejected");

    bad = good;
    bad[5] = 0x00;  // systemDefault
    bad[6] = 0x01;  // ...with a non-zero index
    ok(rejected(bad.data(), bad.size()), "non-canonical default rejected");

    ok(rejected(good.data(), good.size() - 1), "short descriptor rejected");
    std::uint8_t longer[19] = {};
    std::memcpy(longer, good.data(), good.size());
    ok(rejected(longer, sizeof(longer)), "trailing byte rejected");
    ok(rejected(nullptr, good.size()), "null bytes rejected");
    ok(!DeviceConfig::decode(good.data(), good.size(), nullptr),
       "null output rejected");
  }

  // CLI parsers: non-negative decimal only, with typed overflow refusals.
  {
    DeviceConfig cfg;
    std::string err;
    ok(!parse_device_index("-1", &cfg, &err), "negative index rejected");
    ok(!err.empty(), "negative index has an error");
    ok(!parse_device_index("abc", &cfg, &err), "non-numeric index rejected");
    ok(!parse_device_index("", &cfg, &err), "empty index rejected");
    ok(!parse_device_index("4294967296", &cfg, &err),
       "index beyond uint32 rejected");
    ok(parse_device_index("4294967295", &cfg, &err),
       "largest uint32 index accepted");
    ok(cfg.device_index == 4294967295u, "largest index stored");

    ok(!parse_memory_reserve_mib("-5", &cfg, &err),
       "negative reserve rejected");
    ok(!parse_memory_reserve_mib("1.5", &cfg, &err),
       "fractional reserve rejected");
    ok(!parse_memory_reserve_mib("18446744073709551615", &cfg, &err),
       "reserve overflow rejected");
    ok(parse_memory_reserve_mib("0", &cfg, &err), "zero reserve accepted");
    ok(cfg.memory_reserve_bytes == 0, "zero reserve stored");
  }

  {
    DeviceConfig cfg;
    std::string err;
    parse_device_index("1", &cfg, &err);
    parse_memory_reserve_mib("256", &cfg, &err);
    const std::string line = describe_device_config(cfg);
    ok(line.find("selection=index") != std::string::npos,
       "describe names the selection");
    ok(line.find("index=1") != std::string::npos, "describe carries the index");
    ok(line.find("reserve=256MiB") != std::string::npos,
       "describe carries the reserve in MiB");
    ok(line.find("fingerprint=0x") != std::string::npos,
       "describe carries the fingerprint");
  }

  std::printf("device_config_smoke: %d checks passed\n", checks);
  return 0;
}
