// tetopath — OSL source front-end robustness/fuzz gate (design/65 F7).
//
// The front end must be total over arbitrary source text: every input either
// compiles or produces at least one located `file:line:column` error. A crash,
// hang, silent `ok = false` with no diagnostic, or success that also reports an
// error is a gate failure.
//
// The corpus is deterministic and self-contained: the 11 opt-in `library/osl`
// shaders, every truncation at a fixed stride, seeded byte/range mutations, and
// deliberate pathological nesting. No external compiler, corpus, or random
// device is involved, so a failure reproduces exactly.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "osl/frontend/frontend.h"

using namespace tetopath::osl::frontend;

namespace {

int checks = 0;
int cases = 0;

void fail(const std::string& what) {
  std::printf("FAIL %d: %s\n", checks + 1, what.c_str());
  std::exit(1);
}

void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) fail(what);
}

std::string read_file(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    std::printf("FAIL: cannot read %s\n", path.c_str());
    std::exit(1);
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return buffer.str();
}

struct Observation {
  bool ok = false;
  int errors = 0;
  std::string first_code;
  std::string first_location;
};

Observation observe(const std::string& path, const std::string& source) {
  CompileOptions options;
  options.path = path;
  options.lower_to_ir = true;
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(source, options, &sink);

  Observation observation;
  observation.ok = result.ok;
  for (const Diagnostic& diagnostic : sink.diagnostics()) {
    if (diagnostic.severity != DiagnosticSeverity::kError) continue;
    ++observation.errors;
    if (observation.first_code.empty()) {
      observation.first_code = diagnostic.code;
      observation.first_location =
          result.sources.format_location(diagnostic.span.begin);
      ok(!diagnostic.code.empty(),
         path + ": every error has a stable diagnostic code");
      ok(diagnostic.span.begin.file != kInvalidFile &&
             diagnostic.span.begin.line >= 1 &&
             diagnostic.span.begin.column >= 1,
         path + ": error '" + diagnostic.code + "' is located");
    }
  }

  if (result.ok) {
    ok(observation.errors == 0,
       path + ": a successful compile reports no errors");
  } else {
    ok(observation.errors > 0,
       path + ": a refused compile reports at least one error");
  }
  return observation;
}

void check_source(const std::string& label, const std::string& source) {
  ++cases;
  const Observation first = observe(label, source);
  // Determinism: the same bytes must classify and locate identically. This is
  // the same replay property the plan cache relies on.
  const Observation second = observe(label, source);
  ok(first.ok == second.ok,
     label + ": repeat compile keeps the same outcome");
  ok(first.errors == second.errors,
     label + ": repeat compile keeps the same error count");
  ok(first.first_code == second.first_code,
     label + ": repeat compile keeps the first diagnostic code");
  ok(first.first_location == second.first_location,
     label + ": repeat compile keeps the first diagnostic location");
}

void check_pathological_nesting() {
  // Each shape crashed or highlighted an unbounded recursion path before the
  // parser's F7 depth guards: parentheses, unary operators, assignment chains,
  // ternaries, calls, and statements all recurse in the grammar.
  std::string parens = "shader s(output float x = 0) { x = ";
  for (int i = 0; i < 4096; ++i) parens += '(';
  parens += "1";
  for (int i = 0; i < 4096; ++i) parens += ')';
  parens += "; }";
  check_source("fuzz/deep-parens.osl", parens);

  std::string blocks = "shader s(output float x = 0) {";
  for (int i = 0; i < 4096; ++i) blocks += '{';
  blocks += "x = 1;";
  for (int i = 0; i < 4096; ++i) blocks += '}';
  blocks += '}';
  check_source("fuzz/deep-blocks.osl", blocks);

  std::string unary = "shader s(output float x = 0) { x = ";
  for (int i = 0; i < 4096; ++i) unary += '!';
  unary += "0; }";
  check_source("fuzz/deep-unary.osl", unary);

  std::string assignment = "shader s(output float x = 0) { float a = 0; ";
  for (int i = 0; i < 4096; ++i) assignment += "a = ";
  assignment += "1; }";
  check_source("fuzz/deep-assignment.osl", assignment);

  std::string ternary = "shader s(output float x = 0) { x = ";
  for (int i = 0; i < 2048; ++i) ternary += "1 ? ";
  ternary += "1";
  for (int i = 0; i < 2048; ++i) ternary += " : 0";
  ternary += "; }";
  check_source("fuzz/deep-ternary.osl", ternary);

  std::string calls = "shader s(output float x = 0) { x = ";
  for (int i = 0; i < 2048; ++i) calls += "max(";
  calls += "1";
  for (int i = 0; i < 2048; ++i) calls += ", 0)";
  calls += "; }";
  check_source("fuzz/deep-calls.osl", calls);
}

void check_malformed_snippets() {
  static const char* const snippets[] = {
      "",
      "\n\n   \n",
      "shader",
      "shader s",
      "shader s(",
      "shader s( {",
      "shader s(output float x = 0) {",
      "shader s(output float x = 0) { x = ; }",
      "shader s(output float x = 0) { x = 1 }",
      "shader s(output float x = 0) { float a[2] = {1, 2, 3; }",
      "shader s(output float x = 0) { if (1) { x = 1; } else {",
      "shader s(output float x = 0) { for (;;) { break; }",
      "shader s(output float x = 0) { struct S { float a; } x = S; }",
      "shader s(output float x = 0) { x = 1e; }",
      "shader s(output float x = 0) { x = 0x; }",
      "shader s(output float x = 0) { x = \"unterminated; }",
      "shader s(output float x = 0) { x = 1; } /*",
      "/* unterminated",
      "#include \"does-not-exist.h\"\nshader s(output float x = 0) { x = 1; }",
      "#include <does-not-exist.h>\nshader s(output float x = 0) { x = 1; }",
      "#if 1\nshader s(output float x = 0) { x = 1; }",
      "#endif\nshader s(output float x = 0) { x = 1; }",
      "#define\nshader s(output float x = 0) { x = 1; }",
      "#define F(x, y) x + y\nshader s(output float x = 0) { x = F(1); }",
      "#define A A\nshader s(output float x = 0) { x = A; }",
      "#line 10 \"generated.osl\"\nshader s(output float x = 0) { x = 1; }",
      "#pragma omp\nshader s(output float x = 0) { x = 1; }",
      "shader s(output float x = 0) { x = P @@ N; }",
      "shader s(output float x = 0) { x = 1 ? 2; }",
      "shader s(output float x = 0) { x = f(; }",
      "shader s(output float x = 0) { x = arr[; }",
      "shader s(output float x = 0) { x = .5.; }",
      "shader s(output float x = 0) { x = 1; } shader t(",
      "struct S { S s; }; shader s(output float x = 0) { S v; x = v.s.s; }",
      "shader s(output float x = 0) { x = 1; x += ; }",
      "shader s(output float x = 0) { x = 1; } garbage",
      "\x00\x01\x02 shader",
      "shader s(output float x = 0) { x = 1; }\n\xff\xfe",
  };
  for (const char* snippet : snippets) {
    check_source("fuzz/snippet.osl", snippet);
  }
}

// Tiny deterministic xorshift; no dependency on <random> implementation.
class Rng {
 public:
  explicit Rng(uint64_t seed) : state_(seed) {}
  uint32_t next() {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 7;
    state_ ^= state_ << 17;
    return static_cast<uint32_t>(state_ >> 16);
  }
  std::size_t below(std::size_t limit) {
    return limit == 0 ? 0 : static_cast<std::size_t>(next()) % limit;
  }

 private:
  uint64_t state_;
};

void mutate(const std::string& seed, Rng* rng, std::string* out) {
  static const char* const insertions[] = {
      "{", "}", "(", ")", "[", "]", ";", ",", "\"", "'", "/*", "*/",
      "#define", "#if", "#endif", "\\", "\n", " shader ", " output ",
      " closure color ", " struct ", " float ", " = ", " ? ",
  };
  *out = seed;
  const int changes = 1 + static_cast<int>(rng->below(4));
  for (int change = 0; change < changes; ++change) {
    if (out->empty()) {
      *out = insertions[rng->below(sizeof(insertions) / sizeof(*insertions))];
      continue;
    }
    const std::size_t position = rng->below(out->size());
    switch (rng->below(5)) {
      case 0: {  // truncate
        out->resize(position);
        break;
      }
      case 1: {  // delete a range
        const std::size_t length = 1 + rng->below(32);
        out->erase(position, length);
        break;
      }
      case 2: {  // insert a token
        out->insert(
            position,
            insertions[rng->below(sizeof(insertions) / sizeof(*insertions))]);
        break;
      }
      case 3: {  // replace a range with printable noise
        static const char alphabet[] =
            "{}()[];,.#<>/\\\"' abcdefghijklmnopqrstuvwxyz0123456789\n\t";
        const std::size_t length = 1 + rng->below(24);
        for (std::size_t i = 0; i < length && position + i < out->size(); ++i)
          (*out)[position + i] =
              alphabet[rng->below(sizeof(alphabet) - 1)];
        break;
      }
      case 4: {  // duplicate a range
        const std::size_t length = 1 + rng->below(64);
        const std::string chunk = out->substr(position, length);
        out->insert(position, chunk);
        break;
      }
    }
    if (out->size() > 65536) out->resize(65536);
  }
}

void check_mutations(const std::vector<std::string>& seeds) {
  Rng rng(0x9e3779b97f4a7c15ull);
  std::string text;
  for (int i = 0; i < 400; ++i) {
    const std::string& seed = seeds[rng.below(seeds.size())];
    mutate(seed, &rng, &text);
    check_source("fuzz/mutation.osl", text);
  }
}

}  // namespace

int main() {
  static const char* const library_sources[] = {
      "library/osl/ChPatterns/ChPatterns.osl",
      "library/osl/ElJuliaSets/ElJuliaSets.osl",
      "library/osl/LGVeinedMarble/LGVeinedMarble.osl",
      "library/osl/MABarbWire/MABarbWire.osl",
      "library/osl/MAChainLink/MAChainLink.osl",
      "library/osl/MAChainmail/MAChainmail.osl",
      "library/osl/MAGaborCloth/MAGaborNoise.osl",
      "library/osl/MAWoodGrain/MAWoodGrain.osl",
      "library/osl/MRMandelbrot/MRMandelbrot.osl",
      "library/osl/SAMandelbrot/SAMandelbrot.osl",
      "library/osl/TDcell_noise/TDcell_noise.osl",
  };

  std::vector<std::string> seeds;
  for (const char* path : library_sources) {
    std::string source = read_file(path);
    ok(!source.empty(), std::string("fuzz seed is readable: ") + path);
    seeds.push_back(source);
    // Every truncation is a distinct program prefix; a fixed stride keeps the
    // gate fast while still crossing every declaration in the shader.
    for (std::size_t length = 0; length <= source.size(); length += 61) {
      check_source(std::string("fuzz/truncated-") + path,
                   source.substr(0, length));
    }
    check_source(std::string("fuzz/truncated-") + path,
                 source.substr(0, source.size() - 1));
    check_source(std::string("fuzz/whole-") + path, source);
  }

  check_malformed_snippets();
  check_pathological_nesting();
  check_mutations(seeds);

  std::printf("osl_frontend_fuzz: PASS (%d checks, %d cases)\n", checks, cases);
  return 0;
}
