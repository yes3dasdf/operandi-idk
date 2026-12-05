// tetopath — OSL `printf` debug-ring contract (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// Shader `printf` never writes stdout. The generated MSL appends one record per
// execution to a device ring; the host reads it after the dispatch and formats
// the scalar slots from compile-time site metadata. Formatting on the host
// keeps the GPU path allocation-free and makes the exact C conversion
// semantics (width, precision, flags) the host libc's, not a hand-written MSL
// formatter.
//
// The emitter reflects one `OslPrintSite` per call: the format string with
// aggregate arguments already expanded to one scalar conversion per component
// (OSL's `llvm_gen_printf` rule) and one metadata entry per expanded argument.
// A record carries only the site index and the raw 32-bit scalar slots
// (float bits via `as_type<uint>`, ints as `uint(int)`); string arguments are
// compile-time text in the site metadata and do not occupy a slot.
//
// `kernels.metal` mirrors the ring layout and the contract smoke test pins the
// capacity/arg-cap defines. Change both sides together.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/shader_contract.h"

namespace tetopath {

// Fixed ring shape. A debug print is diagnostic, not a data channel: the ring
// is bounded and overflow is counted instead of growing or blocking.
inline constexpr uint32_t kOslPrintRingCapacity =
    shader::kOslPrintRingCapacity;
inline constexpr uint32_t kOslPrintMaxArgs = shader::kOslPrintMaxArgs;
inline constexpr uint32_t kOslPrintRecordBytes = 16 + 4 * kOslPrintMaxArgs;
inline constexpr uint32_t kOslPrintRingBytes =
    16 + kOslPrintRingCapacity * kOslPrintRecordBytes;

// Host mirror of `OslPrintRecord` in the generated MSL (`kernels.metal`). The
// two `reserved` words keep the 16-byte header alignment explicit.
struct OslPrintRecordValues {
  uint32_t site = 0;
  uint32_t count = 0;  // scalar slots written, <= kOslPrintMaxArgs
  uint32_t reserved[2] = {0, 0};
  uint32_t values[kOslPrintMaxArgs] = {0};
};

// Host mirror of `OslPrintRing`. `head`/`overflow` are `atomic_uint` on the
// GPU; both are plain 32-bit words in host-visible shared memory.
struct OslPrintRingValues {
  uint32_t head = 0;      // total records attempted, may exceed capacity
  uint32_t overflow = 0;  // records rejected after the ring filled
  uint32_t reserved[2] = {0, 0};
  OslPrintRecordValues records[kOslPrintRingCapacity];
};

static_assert(sizeof(OslPrintRecordValues) == kOslPrintRecordBytes,
              "OslPrintRecord must match the generated MSL layout");
static_assert(sizeof(OslPrintRingValues) == kOslPrintRingBytes,
              "OslPrintRing must match the generated MSL layout");
static_assert(kOslPrintRecordBytes == 80, "OslPrintRecord is 80 B");

// One expanded argument in execution/format order. `kString` carries its
// compile-time text; the other kinds consume one `values[]` slot.
struct OslPrintArg {
  enum class Kind : uint32_t {
    kInt = 0,
    kFloat = 1,
    kString = 2,
  };
  Kind kind = Kind::kInt;
  std::string text;  // kString only
};

// Compile-time metadata for one `printf` call site. `format` uses the same
// conversion letters as OSL (`%d %i %o %u %x %X %f %e %g %s` and `%%`) with
// aggregate arguments expanded and format/data mismatches coerced exactly like
// OSL: an integer argument forces an integer conversion, a float/triple forces
// a float conversion, and a string forces `s`.
struct OslPrintSite {
  std::string format;
  std::vector<OslPrintArg> args;
  int line = 0;  // OSL source line, 0 when the hint is absent
};

// Format one committed record. Returns false and fills `err` when the record
// or site metadata is malformed (a stale artifact or an emitter bug), never a
// silently truncated line.
bool format_osl_print_record(const OslPrintRingValues& ring, uint32_t index,
                             const std::vector<OslPrintSite>& sites,
                             std::string* out, std::string* err);

// Format every committed record in execution order. `lines` may be null to
// only report overflow. `overflow` is the ring's rejected-record count.
bool format_osl_print_ring(const OslPrintRingValues& ring,
                           const std::vector<OslPrintSite>& sites,
                           std::vector<std::string>* lines, uint32_t* overflow,
                           std::string* err);

}  // namespace tetopath
