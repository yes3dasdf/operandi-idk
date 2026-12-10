// tetopath — MSL `printf` debug-ring runtime for OSL programs
// (docs/design/29-osl-gpu-compiler.md O2, docs/design/29 §3).
//
// This header is a string, not compiled C++: it is prepended to every hit-role
// MSL artifact (surface Stage A, closure Stage B and pattern) so the typed
// entry and the uniform link wrapper can take a `device OslPrintRing *`.
// Shader `printf` appends one record per execution with the compile-time site
// id and raw scalar slots. The host reads and formats the ring after the
// dispatch (`include/tetopath/osl_print.h`); nothing writes stdout.
//
// The ring is bounded: `osl_print_reserve` atomically advances `head` and
// counts rejected records in `overflow` once the capacity is reached. This is a
// diagnostic channel, not a data stream, so a full ring never blocks or grows.
#pragma once

#include <string>

#include "tetopath/osl_print.h"

namespace tetopath::osl {

inline std::string msl_printf_runtime() {
  std::string out;
  out += "#define OSL_PRINT_RING_CAPACITY ";
  out += std::to_string(kOslPrintRingCapacity);
  out += "u\n";
  out += "#define OSL_PRINT_MAX_ARGS ";
  out += std::to_string(kOslPrintMaxArgs);
  out += "u\n";
  out += R"MSL(
// ── OSL printf debug ring (records are formatted on the host) ───────────────

struct OslPrintRecord {
  uint site;
  uint count;
  uint reserved[2];
  uint values[OSL_PRINT_MAX_ARGS];
};

struct OslPrintRing {
  atomic_uint head;
  atomic_uint overflow;
  uint reserved[2];
  OslPrintRecord records[OSL_PRINT_RING_CAPACITY];
};

// Returns a free record index, or 0xffffffff when the ring is full. The
// overflow counter is host-readable so a truncated debug log is explicit.
inline uint osl_print_reserve(device OslPrintRing *ring) {
  if (ring == nullptr) return 0xffffffffu;
  const uint slot =
      atomic_fetch_add_explicit(&ring->head, 1u, memory_order_relaxed);
  if (slot < OSL_PRINT_RING_CAPACITY) return slot;
  atomic_fetch_add_explicit(&ring->overflow, 1u, memory_order_relaxed);
  return 0xffffffffu;
}
)MSL";
  return out;
}

}  // namespace tetopath::osl
