// tetopath — F1 film-slot model gate (docs/design/60).
//
// Pins: the slot order/name set, the byte arithmetic against AovBuffers'
// component counts, the lookup helper, and the summary token string verbatim
// for the canonical cases. Pure portable C++ — no Metal, no supervisor.
#include "tetopath/film_layout.h"

#include "tetopath/aov.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

void expect_slot(const tetopath::FilmLayout& l, const char* name, size_t bytes,
                 bool present) {
  const tetopath::FilmSlot* s = l.find(name);
  if (!s) {
    std::fprintf(stderr, "FAIL: missing slot %s\n", name);
    ++failures;
    return;
  }
  if (!(s->bytes == bytes)) {
    std::fprintf(stderr, "FAIL: slot %s bytes %zu != %zu\n", name, s->bytes,
                 bytes);
    ++failures;
  }
  if (!(s->present == present)) {
    std::fprintf(stderr, "FAIL: slot %s present %d != %d\n", name,
                 int(s->present), int(present));
    ++failures;
  }
}

void expect_summary(const tetopath::FilmLayout& l, const char* want) {
  const std::string got = tetopath::summarize_film_layout(l);
  if (got != want) {
    std::fprintf(stderr, "FAIL: summary\n  got  %s\n  want %s\n", got.c_str(),
                 want);
    ++failures;
  }
}

}  // namespace

int main() {
  using namespace tetopath;

  const int W = 640, H = 360;
  const size_t px = size_t(W) * size_t(H);
  const size_t f = sizeof(float);

  // Case 1: canonical 640x360, no AOV passes. Beauty only; the carved absent
  // targets exist by name with zero bytes.
  FilmLayout a = compute_film_layout(W, H, 0);
  expect(a.slots.size() == 10, "ten named slots (design/60 order)");
  expect_slot(a, "beauty", px * 3 * f, true);
  expect_slot(a, "aov:normal", 0, false);
  expect_slot(a, "aov:depth", 0, false);
  expect_slot(a, "aov:material", 0, false);
  expect_slot(a, "aov:albedo", 0, false);
  expect_slot(a, "deep", 0, false);
  expect_slot(a, "deep_bins", 0, false);
  expect_slot(a, "deep_counts", 0, false);
  expect_slot(a, "cryptomatte", 0, false);
  expect_slot(a, "photonvote", 0, false);
  expect(a.present_bytes == px * 3 * f, "present bytes = beauty");
  expect(a.find("no_such_slot") == nullptr, "unknown slot lookup is null");
  // Order pin: beauty first, then the four AOV slots, then the five absent
  // targets in the carved contract order.
  expect(std::string(a.slots[0].name) == "beauty" &&
             std::string(a.slots[1].name) == "aov:normal" &&
             std::string(a.slots[2].name) == "aov:depth" &&
             std::string(a.slots[3].name) == "aov:material" &&
             std::string(a.slots[4].name) == "aov:albedo" &&
             std::string(a.slots[5].name) == "deep" &&
             std::string(a.slots[6].name) == "deep_bins" &&
             std::string(a.slots[7].name) == "deep_counts" &&
             std::string(a.slots[8].name) == "cryptomatte" &&
             std::string(a.slots[9].name) == "photonvote",
         "slot order matches design/60");
  expect_summary(a,
                 "beauty=2764800 aov:normal=0 aov:depth=0 aov:material=0 "
                 "aov:albedo=0 deep=0 deep_bins=0 deep_counts=0 cryptomatte=0 "
                 "photonvote=0");

  // Case 2: every AOV bit. Components mirror struct AovBuffers: normal/albedo
  // 3, depth/material 1, all fp32.
  FilmLayout b = compute_film_layout(W, H, kAovBitAll);
  expect_slot(b, "aov:normal", px * 3 * f, true);
  expect_slot(b, "aov:depth", px * 1 * f, true);
  expect_slot(b, "aov:material", px * 1 * f, true);
  expect_slot(b, "aov:albedo", px * 3 * f, true);
  expect(b.present_bytes == px * (3 + 3 + 1 + 1 + 3) * f,
         "present bytes = beauty + all AOV rows");

  // Case 3: a single named bit (normal|depth only).
  FilmLayout c =
      compute_film_layout(W, H, kAovBitNormal | kAovBitDepth);
  expect_slot(c, "aov:normal", px * 3 * f, true);
  expect_slot(c, "aov:depth", px * 1 * f, true);
  expect_slot(c, "aov:material", 0, false);
  expect_slot(c, "aov:albedo", 0, false);
  expect(c.present_bytes == px * (3 + 1) * f + px * 3 * f,
         "present bytes = beauty + normal + depth");
  expect_summary(c,
                 "beauty=2764800 aov:normal=2764800 aov:depth=921600 "
                 "aov:material=0 aov:albedo=0 deep=0 deep_bins=0 deep_counts=0 "
                 "cryptomatte=0 photonvote=0");

  // Case 4: degenerate extent — no present slot at all.
  FilmLayout d = compute_film_layout(0, 0, 0);
  expect(d.slots.size() == 10, "slot names stable at zero extent");
  expect_slot(d, "beauty", 0, false);
  expect(d.present_bytes == 0, "zero extent has no present bytes");

  // Case 5: unknown mask bits never widen the layout.
  FilmLayout e = compute_film_layout(W, H, kAovBitAll | 0xF000u);
  expect(e.present_bytes == b.present_bytes,
         "unknown mask bits are dropped, not budgeted");

  if (failures) {
    std::fprintf(stderr, "film_layout_smoke: %d failures\n", failures);
    return 1;
  }
  std::printf("film_layout_smoke: ok (5 cases)\n");
  return 0;
}
