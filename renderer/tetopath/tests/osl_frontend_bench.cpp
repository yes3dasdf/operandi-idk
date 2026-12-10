// tetopath — OSL source front-end library benchmark and cache-identity report
// (design/65 F7).
//
// This is a report, not a wall-clock gate: timings are printed for the machine
// that runs it. `--check` gates the parts that must be stable everywhere:
//
//   - all 11 `library/osl` shaders classify as 9 lowering / 2 named refusals;
//   - every lowering shader emits MSL successfully;
//   - the F6 cache token is 16 hex, distinct across shaders, and identical on
//     a second cold compile of the same bytes;
//   - a refused shader reports the same first diagnostic on replay.
//
// There is no persistent front-end cache: every run compiles cold. The "cache
// hit" line reports the downstream consequence — a repeated compile produces
// the same `PlanOslProgram::source_hash`, so the existing GPU library cache
// would hit rather than recompile.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "osl/frontend/frontend.h"
#include "osl/msl_emitter.h"

using namespace tetopath::osl;
using namespace tetopath::osl::frontend;

namespace {

struct LibraryShader {
  const char* path;
  const char* expected_refusal;  // empty: must lower
};

static const LibraryShader kLibrary[] = {
    {"library/osl/ChPatterns/ChPatterns.osl", "sema/unsupported-type"},
    {"library/osl/ElJuliaSets/ElJuliaSets.osl", ""},
    {"library/osl/LGVeinedMarble/LGVeinedMarble.osl",
     "lower/closure-default-not-in-f5"},
    {"library/osl/MABarbWire/MABarbWire.osl", ""},
    {"library/osl/MAChainLink/MAChainLink.osl", ""},
    {"library/osl/MAChainmail/MAChainmail.osl", ""},
    {"library/osl/MAGaborCloth/MAGaborNoise.osl", ""},
    {"library/osl/MAWoodGrain/MAWoodGrain.osl", ""},
    {"library/osl/MRMandelbrot/MRMandelbrot.osl", ""},
    {"library/osl/SAMandelbrot/SAMandelbrot.osl", ""},
    {"library/osl/TDcell_noise/TDcell_noise.osl", ""},
};

struct Row {
  std::string path;
  bool ok = false;
  std::string status;      // "ok" or the first diagnostic code
  std::string token;       // F6 cache identity, empty when refused
  std::string role;
  std::size_t bytes = 0;   // source bytes read
  std::size_t msl_bytes = 0;
  double frontend_ms = 0.0;
  double emit_ms = 0.0;
};

std::string read_text(const std::string& path, std::size_t* bytes) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    std::printf("FAIL: cannot read %s\n", path.c_str());
    std::exit(1);
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  const std::string text = buffer.str();
  *bytes = text.size();
  return text;
}

double elapsed_ms(std::chrono::steady_clock::time_point begin,
                  std::chrono::steady_clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - begin).count();
}

Row compile_row(const LibraryShader& shader) {
  Row row;
  row.path = shader.path;
  read_text(shader.path, &row.bytes);

  CompileOptions options;
  options.path = shader.path;
  options.lower_to_ir = true;
  DiagnosticSink sink;
  const auto begin = std::chrono::steady_clock::now();
  CompileResult result = compile_osl_file(shader.path, options, &sink);
  const auto parsed = std::chrono::steady_clock::now();
  row.frontend_ms = elapsed_ms(begin, parsed);
  row.ok = result.ok;
  row.role = shader_role_name(result.role);
  if (!result.ok) {
    for (const Diagnostic& diagnostic : sink.diagnostics()) {
      if (diagnostic.severity == DiagnosticSeverity::kError) {
        row.status = diagnostic.code;
        break;
      }
    }
    return row;
  }

  row.token = source_cache_token(result);
  MslEmitOptions emit_options;
  emit_options.role = row.role;
  emit_options.source_kind = "osl";
  emit_options.frontend_version = result.frontend_version;
  MslArtifact artifact;
  MslError emit_error;
  const auto emit_begin = std::chrono::steady_clock::now();
  const bool emitted =
      emit_msl(result.module, emit_options, &artifact, &emit_error);
  const auto emit_end = std::chrono::steady_clock::now();
  row.emit_ms = elapsed_ms(emit_begin, emit_end);
  if (!emitted) {
    row.ok = false;
    row.status = "emit: " + emit_error.format();
    return row;
  }
  row.status = "ok";
  row.msl_bytes = artifact.source.size();
  return row;
}

void fail(const std::string& what) {
  std::printf("FAIL: %s\n", what.c_str());
  std::exit(1);
}

bool is_hex16(const std::string& text) {
  if (text.size() != 16) return false;
  for (char c : text) {
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!hex) return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  bool check = false;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--check") {
      check = true;
    } else {
      std::printf("usage: %s [--check]\n", argv[0]);
      return 2;
    }
  }

  std::vector<Row> first;
  std::vector<Row> second;
  for (const LibraryShader& shader : kLibrary) {
    first.push_back(compile_row(shader));
    second.push_back(compile_row(shader));
  }

  std::printf(
      "osl_frontend_bench: %zu library shaders, front end %s (cold compile)\n",
      sizeof(kLibrary) / sizeof(*kLibrary), kFrontendVersion);
  std::printf("%-54s %7s %10s %10s %8s %8s  %s\n", "shader", "bytes",
              "frontend", "msl-emit", "ir/msl", "role", "status");
  std::size_t lowered = 0;
  std::size_t refused = 0;
  double total_frontend = 0.0;
  double total_emit = 0.0;
  std::set<std::string> tokens;
  std::size_t stable_tokens = 0;
  for (std::size_t i = 0; i < first.size(); ++i) {
    const Row& row = first[i];
    total_frontend += row.frontend_ms;
    total_emit += row.emit_ms;
    if (row.ok) {
      ++lowered;
      tokens.insert(row.token);
    } else {
      ++refused;
    }
    std::printf("%-54s %7zu %8.3fms %8.3fms %8zu %8s  %s\n",
                row.path.c_str(), row.bytes, row.frontend_ms, row.emit_ms,
                row.msl_bytes, row.role.c_str(), row.status.c_str());

    // Replay identity: the same source bytes must produce the same result and
    // the same cache token on a second cold compile.
    const Row& replay = second[i];
    if (row.ok != replay.ok || row.status != replay.status) {
      fail(row.path + ": replay changed classification '" + row.status +
           "' -> '" + replay.status + "'");
    }
    if (row.ok) {
      if (row.token != replay.token)
        fail(row.path + ": replay changed cache token '" + row.token + "' -> '" +
             replay.token + "'");
      ++stable_tokens;
    }
  }

  std::printf(
      "summary: %zu lower, %zu named refusals; %.3f ms front end, %.3f ms MSL "
      "emit\n",
      lowered, refused, total_frontend, total_emit);
  std::printf(
      "cache identity: %zu/%zu lowering tokens stable on replay, %zu unique "
      "tokens, %zu collision(s); downstream hits %zu/%zu, no persistent "
      "front-end cache\n",
      stable_tokens, lowered, tokens.size(),
      lowered > tokens.size() ? lowered - tokens.size() : 0, stable_tokens,
      lowered);

  if (!check) return 0;

  // The matrix is part of the F7 gate, not just decoration.
  if (lowered != 9 || refused != 2)
    fail("library matrix is " + std::to_string(lowered) + " lower / " +
         std::to_string(refused) + " refused, expected 9 / 2");
  if (stable_tokens != lowered)
    fail("not every lowering shader replayed its cache token");
  if (tokens.size() != lowered)
    fail("cache-token collision across distinct library shaders");
  for (std::size_t i = 0; i < first.size(); ++i) {
    const Row& row = first[i];
    if (row.ok && !is_hex16(row.token))
      fail(row.path + ": cache token is not 16 lowercase hex: '" + row.token +
           "'");
    if (!row.ok && row.status.empty())
      fail(row.path + ": refusal did not name a diagnostic code");
    const std::string expected = kLibrary[i].expected_refusal;
    if (row.ok != expected.empty())
      fail(row.path + ": expected " +
           (expected.empty() ? "lowering" : "refusal '" + expected + "'") +
           ", got '" + row.status + "'");
    if (!row.ok && row.status != expected)
      fail(row.path + ": expected refusal '" + expected + "', got '" +
           row.status + "'");
  }
  return 0;
}
