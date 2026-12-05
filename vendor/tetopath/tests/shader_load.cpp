// tetopath — Metal-side shader load smoke.
//
// Loads the library + manifest through the public pipeline path, joins the
// asynchronous default-key prewarm, and checks the OV4 registry rules:
//
//   - the default transport PSO is prewarmed exactly once;
//   - every valid feature subset compiles its own function-constant variant
//     (keyed by ShaderKey::hash) and is reused on the second request;
//   - compile milliseconds and the live variant count are reported;
//   - an invalid key (reserved bit, or a bit the entry does not consume) fails
//     loudly and compiles nothing;
//   - the film PSO is lazy and adaptive film is a distinct variant;
//   - the per-entry variant cap refuses a new compile with a named error
//     (`--expect-cap`, cap forced to 1).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "tetopath/gpu.h"
#include "tetopath/shader_contract.h"

namespace {

int g_checks = 0;

void ok(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", g_checks, what.c_str());
    std::exit(1);
  }
}

struct ArchiveStats {
  int hits = -1;
  int misses = -1;
  int added = -1;
  int compiled = -1;
  int created = -1;
  bool enabled = false;
  bool disabled = false;
  std::string path;
};

int field_int(const std::string& line, const char* key) {
  const std::string needle = std::string(key) + "=";
  const size_t p = line.find(needle);
  return p == std::string::npos ? -1 : std::atoi(line.c_str() + p + needle.size());
}

bool parse_archive_line(const std::string& out, ArchiveStats* st) {
  const size_t marker = out.find("ARCHIVE_STATS ");
  if (marker == std::string::npos) return false;
  std::string line = out.substr(marker + std::strlen("ARCHIVE_STATS "));
  st->hits = field_int(line, "hits");
  st->misses = field_int(line, "misses");
  st->added = field_int(line, "added");
  st->compiled = field_int(line, "compiled");
  st->created = field_int(line, "created");
  st->enabled = field_int(line, "enabled") == 1;
  st->disabled = field_int(line, "disabled") == 1;
  const size_t p = line.find("path=");
  if (p != std::string::npos) {
    st->path = line.substr(p + 5);
    while (!st->path.empty() &&
           (st->path.back() == '\n' || st->path.back() == '\r' ||
            st->path.back() == ' ')) {
      st->path.pop_back();
    }
  }
  return st->hits >= 0 && st->misses >= 0 && st->added >= 0 &&
         st->compiled >= 0 && st->created >= 0;
}

// One child process = one pipeline init, so cold and warm runs must be
// separate processes. Requests the prewarmed transport key, a rich transport
// variant, and the film key, then prints the archive counters.
int run_archive_child() {
  using namespace tetopath;
  using namespace tetopath::shader;

  ShaderLoadStats s = gpu_shader_stats();
  ok(s.ready, "archive child pipeline is ready: " + s.error);

  std::string err;
  ShaderKey rich = default_key(Entry::Transport);
  rich.features = kFeatureAll;
  ok(gpu_shader_request(rich, &err), "archive child rich key: " + err);
  ok(gpu_shader_request(default_key(Entry::Film), &err),
     "archive child film key: " + err);

  s = gpu_shader_stats();
  std::printf(
      "ARCHIVE_STATS hits=%d misses=%d added=%d compiled=%d created=%d "
      "enabled=%d disabled=%d path=%s\n",
      s.archive_hits, s.archive_misses, s.archive_added, s.pso_compiled,
      s.pso_created, s.archive_enabled ? 1 : 0, s.archive_disabled ? 1 : 0,
      s.archive_path.c_str());
  return 0;
}

int run_archive_parent(const char* exe) {
  namespace fs = std::filesystem;
  using namespace tetopath;

  const char* tmp = std::getenv("TMPDIR");
  std::string base = tmp && *tmp ? tmp : "/tmp";
  std::string tmpl = base + "/tetopath_archive_XXXXXX";
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* made = mkdtemp(buf.data());
  ok(made != nullptr, "create the archive temp directory");
  const std::string dir(made);

  setenv("TETOPATH_PIPELINE_ARCHIVE_DIR", dir.c_str(), 1);
  unsetenv("TETOPATH_PIPELINE_ARCHIVE");
  unsetenv("TETOPATH_DISABLE_CACHE");
  unsetenv("TETOPATH_PIPELINE_ARCHIVE_EPOCH");

  auto run = [&](const std::string& tag, ArchiveStats* st) {
    const std::string cmd = "'" + std::string(exe) + "' --archive-run";
    FILE* pipe = popen(cmd.c_str(), "r");
    ok(pipe != nullptr, tag + ": spawn the child process");
    std::string out;
    char line[4096];
    while (std::fgets(line, sizeof line, pipe)) out += line;
    const int rc = pclose(pipe);
    ok(WIFEXITED(rc) && WEXITSTATUS(rc) == 0,
       tag + ": child exited cleanly: " + out);
    ok(parse_archive_line(out, st), tag + ": child reported stats: " + out);
  };

  auto archive_files = [&]() {
    int n = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
      if (e.path().extension() == ".metallibarchive") ++n;
    }
    return n;
  };

  ArchiveStats cold;
  run("cold", &cold);
  ok(cold.enabled && !cold.disabled, "cold: archive is enabled");
  ok(cold.hits == 0, "cold: no archive hits");
  ok(cold.misses == 3, "cold: three archive misses");
  ok(cold.compiled == 3, "cold: three PSOs compiled");
  ok(cold.added == 3, "cold: three PSOs added to the archive");
  ok(cold.created == 3, "cold: three registry entries created");
  ok(archive_files() == 1, "cold: exactly one archive file written");
  ok(!cold.path.empty() && fs::exists(cold.path),
     "cold: archive path exists on disk");

  ArchiveStats warm;
  run("warm", &warm);
  ok(warm.enabled, "warm: archive is enabled");
  ok(warm.hits == 3, "warm: all three PSOs hit the archive");
  ok(warm.misses == 0, "warm: no archive misses");
  ok(warm.compiled == 0, "warm: nothing compiled");
  ok(warm.added == 0, "warm: nothing added");
  ok(warm.created == 3, "warm: three registry entries created");

  // A corrupt artifact must warn and cold-start, then heal on the next run.
  {
    std::ofstream f(cold.path, std::ios::binary | std::ios::trunc);
    f << "not a Metal binary archive";
  }
  ArchiveStats corrupt;
  run("corrupt", &corrupt);
  ok(corrupt.enabled, "corrupt: archive is recreated");
  ok(corrupt.hits == 0 && corrupt.compiled == 3,
     "corrupt: falls back to the compile path");
  ok(archive_files() == 1, "corrupt: one archive file remains");
  ArchiveStats recovered;
  run("recovered", &recovered);
  ok(recovered.hits == 3 && recovered.compiled == 0,
     "corrupt: the next run is warm again");

  // TETOPATH_DISABLE_CACHE=1 compiles normally and reports the switch.
  setenv("TETOPATH_DISABLE_CACHE", "1", 1);
  ArchiveStats off;
  run("disabled", &off);
  ok(off.disabled && !off.enabled, "disabled: env switch is recorded");
  ok(off.hits == 0 && off.misses == 0 && off.compiled == 3,
     "disabled: compiles without touching the archive");
  unsetenv("TETOPATH_DISABLE_CACHE");

  // An epoch bump changes the key, so the old artifact cannot be reused.
  setenv("TETOPATH_PIPELINE_ARCHIVE_EPOCH", "2", 1);
  ArchiveStats epoch;
  run("epoch", &epoch);
  ok(epoch.enabled && epoch.hits == 0 && epoch.compiled == 3,
     "epoch: a new key starts cold");
  ok(archive_files() == 2, "epoch: the old archive is retained");
  ArchiveStats epoch_warm;
  run("epoch-warm", &epoch_warm);
  ok(epoch_warm.hits == 3 && epoch_warm.compiled == 0,
     "epoch: the new key warms independently");
  unsetenv("TETOPATH_PIPELINE_ARCHIVE_EPOCH");

  ArchiveStats back;
  run("epoch-back", &back);
  ok(back.hits == 3 && back.compiled == 0,
     "epoch: the original key is still warm");

  fs::remove_all(dir);
  std::printf("shader_load_smoke[archive]: PASS (%d checks)\n", g_checks);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  using namespace tetopath;
  using namespace tetopath::shader;

  if (argc > 1 && std::string(argv[1]) == "--archive") {
    return run_archive_parent(argv[0]);
  }
  if (argc > 1 && std::string(argv[1]) == "--archive-run") {
    return run_archive_child();
  }

  // The registry gate is about compile/reuse semantics, not the H3 cache. Pin
  // it to the cold path so a developer's warm cache cannot change the counts.
  setenv("TETOPATH_DISABLE_CACHE", "1", 1);

  // Failure-path mode: run one process with an authoritative-but-missing
  // artifact and assert a hard error (never a fallback).
  if (argc > 2 && std::string(argv[1]) == "--expect-error") {
    const std::string which = argv[2];
    const std::string missing = "/nonexistent/tetopath_" + which;
    if (which == "manifest") {
      setenv("TETOPATH_SHADER_MANIFEST", missing.c_str(), 1);
    } else if (which == "metallib") {
      setenv("TETOPATH_METALLIB", missing.c_str(), 1);
    } else {
      std::printf("FAIL: unknown error case %s\n", which.c_str());
      return 1;
    }
    const ShaderLoadStats s = gpu_shader_stats();
    ok(!s.ready, "missing " + which + " is a hard error");
    ok(s.error.find(missing) != std::string::npos,
       "error names the missing path: " + s.error);
    ok(s.pso_count == 0, "no PSO is created after a load failure");
    std::printf("shader_load_smoke[missing-%s]: PASS (%d checks)\n",
                which.c_str(), g_checks);
    return 0;
  }

  // Variant-cap mode: the cap is a loud error before a compile, not a silent
  // fallback to the entry's first PSO.
  if (argc > 1 && std::string(argv[1]) == "--expect-cap") {
    setenv("TETOPATH_SHADER_VARIANT_CAP", "1", 1);
    ShaderLoadStats s = gpu_shader_stats();
    ok(s.ready, "pipeline is ready: " + (s.error.empty() ? s.manifest_path : s.error));
    ok(s.variant_cap == 1, "variant cap override is recorded");
    ok(s.pso_count == 1, "prewarm compiled exactly the default variant");
    const int created_before = s.pso_created;

    ShaderKey rich = default_key(Entry::Transport);
    rich.features = kFeatureAll;  // any second variant trips the cap
    std::string err;
    ok(!gpu_shader_request(rich, &err), "variant cap rejects a new variant");
    ok(err.find("variant cap") != std::string::npos,
       "cap rejection names the cap: " + err);
    s = gpu_shader_stats();
    ok(s.pso_count == 1, "cap rejection created no PSO");
    ok(s.pso_created == created_before, "cap rejection compiled nothing");
    std::printf("shader_load_smoke[cap]: PASS (%d checks)\n", g_checks);
    return 0;
  }

  ShaderLoadStats s = gpu_shader_stats();
  ok(s.ready, "pipeline is ready: " + (s.error.empty() ? s.manifest_path : s.error));
  ok(s.error.empty(), "no load error: " + s.error);
  ok(s.entries == int(kEntryCount), "manifest declares every contract entry");
  ok(s.bindings == int(kNrcTrainBindingCount + kTransportBindingCount +
                       kFilmBindingCount + kDisplayBindingCount +
                       kCausticTraceBindingCount +
                       kPostEntryCount * kPostBindingCount +
                       kDenoisePrepareBindingCount +
                       kDenoiseResolveBindingCount),
     "manifest declares the contract binding count");
  ok(!s.metallib_path.empty(), "metallib path recorded");
  ok(!s.manifest_path.empty(), "manifest path recorded");
  ok(s.contract_hash.size() == 18, "contract hash recorded");
  ok(s.prewarm_joined, "default-key prewarm completed");
  ok(s.pso_count >= 1, "transport PSO is in the registry");
  ok(s.pso_created >= 1, "transport PSO was compiled");
  ok(s.variant_count == s.pso_count, "variant count matches the registry");
  ok(s.variant_cap == int(kShaderVariantCap),
     "registry uses the contract variant cap");
  ok(s.compile_ms > 0.0, "PSO compile time was recorded");
  ok(s.last_compile_ms > 0.0 && s.last_compile_ms <= s.compile_ms,
     "last compile time is part of the total");

  const int pso_before = s.pso_count;
  const int created_before = s.pso_created;
  const double compile_before = s.compile_ms;

  // A richer key is a different function-constant variant, not a reuse.
  ShaderKey rich = default_key(Entry::Transport);
  rich.features = kFeatureAll;
  std::string err;
  ok(gpu_shader_request(rich, &err), "valid feature key resolves: " + err);
  s = gpu_shader_stats();
  ok(s.pso_count == pso_before + 1, "feature subset compiles a distinct PSO");
  ok(s.pso_created == created_before + 1, "the variant was compiled once");
  ok(s.compile_ms > compile_before, "the second compile is reported");

  const int rich_count = s.pso_count;
  const int rich_created = s.pso_created;
  ok(gpu_shader_request(rich, &err), "same feature key re-resolves");
  s = gpu_shader_stats();
  ok(s.pso_count == rich_count, "same key reuses its PSO");
  ok(s.pso_created == rich_created, "same key compiles nothing");

  // The default key still maps to the prewarmed variant.
  ok(gpu_shader_request(default_key(Entry::Transport), &err),
     "default key re-resolves: " + err);
  s = gpu_shader_stats();
  ok(s.pso_count == rich_count, "default key reuses the prewarmed PSO");
  ok(s.pso_created == rich_created, "default key compiles nothing");

  // A reserved bit is rejected before the registry is touched.
  ShaderKey bad = default_key(Entry::Transport);
  bad.features = kFeatureReserved;
  err.clear();
  ok(!gpu_shader_request(bad, &err), "reserved feature bit is rejected");
  ok(err.find("reserved feature bit set") != std::string::npos,
     "rejection names the reason: " + err);
  s = gpu_shader_stats();
  ok(s.pso_count == rich_count, "rejected key creates no PSO");
  ok(s.pso_created == rich_created, "rejected key compiles nothing");

  // A feature bit the entry does not consume is also a loud error.
  ShaderKey unused = default_key(Entry::Film);
  unused.features = kFeatureImages;
  err.clear();
  ok(!gpu_shader_request(unused, &err), "unused feature bit is rejected");
  ok(err.find("feature bit unused by entry") != std::string::npos,
     "unused-bit rejection names the reason: " + err);
  s = gpu_shader_stats();
  ok(s.pso_count == rich_count, "unused-bit key creates no PSO");

  // Film is lazy: the first request creates it, the second reuses it.
  err.clear();
  ok(gpu_shader_request(default_key(Entry::Film), &err),
     "film key resolves: " + err);
  ShaderLoadStats after_film = gpu_shader_stats();
  ok(after_film.pso_count == rich_count + 1, "film adds exactly one PSO");
  ok(after_film.pso_created == rich_created + 1, "film was compiled once");

  ok(gpu_shader_request(default_key(Entry::Film), &err), "film key re-resolves");
  s = gpu_shader_stats();
  ok(s.pso_count == after_film.pso_count, "film PSO stays cached");
  ok(s.pso_created == after_film.pso_created, "film is not recompiled");

  // Adaptive film is a distinct key (the counts map is only read when the
  // constant is on).
  ShaderKey adaptive_film = default_key(Entry::Film);
  adaptive_film.features = kFeatureAdaptive;
  ok(gpu_shader_request(adaptive_film, &err),
     "adaptive film key resolves: " + err);
  s = gpu_shader_stats();
  ok(s.pso_count == after_film.pso_count + 1,
     "adaptive film compiles its own variant");
  ok(s.pso_created == after_film.pso_created + 1,
     "adaptive film was compiled once");
  ok(gpu_shader_request(adaptive_film, &err),
     "adaptive film key re-resolves");
  s = gpu_shader_stats();
  ok(s.pso_count == after_film.pso_count + 1,
     "adaptive film variant stays cached");

  std::printf(
      "shader_load_smoke: PASS (%d checks, %d PSOs, %.2f ms compile, "
      "%.2f ms prewarm)\n",
      g_checks, s.pso_count, s.compile_ms, s.prewarm_ms);
  return 0;
}
