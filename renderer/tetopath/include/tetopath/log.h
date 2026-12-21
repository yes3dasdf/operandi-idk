// tetopath — renderer log lines.
//
// One-way diagnostics from inside the renderer (shader-load stats, publish
// stats, archive and evaluator warnings). `log_line` writes the line to
// stderr exactly as a plain `fprintf(stderr, ...)` did, and also forwards it
// to the host sink when one is installed, so a host embedding the library
// (Operandi's ot_ffi shim) can show the same lines in its own log view
// instead of only on a terminal. With no sink installed the behaviour is
// unchanged: stderr only.
//
// The sink is process-global because some emitters (the Metal pipeline
// singleton in device.mm) have no session of their own. The host installs
// one sink at a time and clears it when that session goes away; the sink
// runs on whatever thread emitted the line and must be cheap and lock-free
// in practice (Operandi's copies the line into a channel/buffer).
#pragma once

#include <cstdarg>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace tetopath {

inline std::function<void(const std::string&)>& log_sink() {
  static std::function<void(const std::string&)> sink;
  return sink;
}

inline std::mutex& log_sink_mutex() {
  static std::mutex mutex;
  return mutex;
}

inline void set_log_sink(std::function<void(const std::string&)> sink) {
  std::lock_guard<std::mutex> lock(log_sink_mutex());
  log_sink() = std::move(sink);
}

// Emits one already-formatted line (no trailing newline) to stderr and to
// the host sink, if any. The sink is copied out from under the lock first,
// so a sink that (indirectly) logs again cannot deadlock.
inline void emit_log_line(const std::string& line) {
  std::fprintf(stderr, "%s\n", line.c_str());
  std::function<void(const std::string&)> sink;
  {
    std::lock_guard<std::mutex> lock(log_sink_mutex());
    sink = log_sink();
  }
  if (sink) sink(line);
}

// Formatted emit_log_line: `log_line("shader.load: archive=%s", path)`. The
// format is sized with a first vsnprintf pass, so long lines (publish.stats)
// are not truncated. A trailing newline in the format is stripped, matching
// the one-line-per-call contract of the fprintf sites this replaces.
inline void log_line(const char* format, ...) {
  va_list args;
  va_start(args, format);
  va_list size_args;
  va_copy(size_args, args);
  const int needed = std::vsnprintf(nullptr, 0, format, size_args);
  va_end(size_args);
  std::string line;
  if (needed > 0) {
    std::vector<char> buffer(static_cast<size_t>(needed) + 1);
    std::vsnprintf(buffer.data(), buffer.size(), format, args);
    line.assign(buffer.data(), static_cast<size_t>(needed));
  }
  va_end(args);
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
    line.pop_back();
  }
  emit_log_line(line);
}

}  // namespace tetopath
