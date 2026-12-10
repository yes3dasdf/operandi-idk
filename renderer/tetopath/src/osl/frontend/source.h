// tetopath — OSL source-management and diagnostics (design/65 §2, F0).
//
// The front end is the in-repo replacement for the external `oslc`. This file
// is deliberately free of lexing, parsing, and IR: it only owns the source
// buffer, stable file/line/column spans, the include stack used by the F1
// preprocessor, and diagnostics that always carry a source location.
//
// No OSL, LLVM, or Metal dependency is allowed here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tetopath::osl::frontend {

// A file is identified by its index in the SourceManager. The id is stable for
// the lifetime of one compile; it is not an on-disk handle.
using FileId = int;
inline constexpr FileId kInvalidFile = -1;

// One owned source buffer. `line_starts` is the byte offset of every line
// after the first; it makes line/column lookup a binary search.
struct SourceFile {
  FileId id = kInvalidFile;
  std::string path;  // diagnostic spelling, e.g. "shaders/foo.osl"
  std::string text;
  std::vector<uint32_t> line_starts;
  FileId included_from = kInvalidFile;  // include-stack parent, if any
};

// A byte offset with its 1-based line/column. `file` is kInvalidFile for a
// synthetic location (there is no default file 0).
struct SourceLocation {
  FileId file = kInvalidFile;
  uint32_t offset = 0;
  uint32_t line = 1;
  uint32_t column = 1;

  bool valid() const { return file != kInvalidFile; }
};

// Half-open byte range [begin, end). Both ends point into the same file.
struct SourceSpan {
  SourceLocation begin;
  SourceLocation end;
};

enum class DiagnosticSeverity { kError, kWarning, kNote };

class SourceManager;

// A stable diagnostic. `code` is the machine tag ("frontend/unimplemented",
// "parse/expected-token", ...); `message` is human text without the location.
struct Diagnostic {
  DiagnosticSeverity severity = DiagnosticSeverity::kError;
  SourceSpan span;
  std::string code;
  std::string message;

  // "path:line:column: severity: message [code]"
  std::string format(const SourceManager& sources) const;
};

// Owns the source files for one compilation. Copyable and movable; a compile
// result carries it so callers can format diagnostics after the fact.
class SourceManager {
 public:
  FileId add_file(std::string path, std::string text,
                  FileId included_from = kInvalidFile);

  const SourceFile* file(FileId id) const;
  SourceFile* file(FileId id);

  // Clamps an out-of-range offset to the file end; an invalid id returns an
  // invalid location.
  SourceLocation location(FileId id, uint32_t offset) const;
  SourceSpan span(FileId id, uint32_t begin, uint32_t end) const;

  // "path:line:column", or "<unknown>" for an invalid location.
  std::string format_location(const SourceLocation& location) const;

  const std::vector<SourceFile>& files() const { return files_; }
  size_t size() const { return files_.size(); }
  bool empty() const { return files_.empty(); }
  void clear();

  // 1 for an empty file, otherwise the number of newline-separated lines.
  size_t line_count(FileId id) const;

 private:
  std::vector<SourceFile> files_;
};

// One active `#include`. F1's preprocessor pushes the included file and the
// resume offset in its parent, and pops it when the file is exhausted.
struct IncludeFrame {
  FileId file = kInvalidFile;
  uint32_t resume_offset = 0;  // offset in the *including* file
  uint32_t include_offset = 0; // offset of the `#include` token, if known
};

class IncludeStack {
 public:
  void push(IncludeFrame frame) { frames_.push_back(frame); }
  bool pop();
  bool empty() const { return frames_.empty(); }
  size_t depth() const { return frames_.size(); }
  const IncludeFrame* top() const;
  bool contains(FileId file) const;  // include-cycle check
  void clear() { frames_.clear(); }

 private:
  std::vector<IncludeFrame> frames_;
};

// Collects diagnostics during one compile. Errors and warnings are kept in
// report order; `has_errors` is the only signal a caller needs to reject a
// result. There is no implicit console output.
class DiagnosticSink {
 public:
  void report(Diagnostic diagnostic);
  void error(const SourceSpan& span, std::string code, std::string message);
  void warning(const SourceSpan& span, std::string code, std::string message);
  void note(const SourceSpan& span, std::string code, std::string message);

  bool has_errors() const;
  size_t error_count() const;
  size_t warning_count() const;
  size_t size() const { return diagnostics_.size(); }
  bool empty() const { return diagnostics_.empty(); }
  const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }
  void clear() { diagnostics_.clear(); }

  // Newline-joined `Diagnostic::format` output, in report order.
  std::string format(const SourceManager& sources) const;

 private:
  std::vector<Diagnostic> diagnostics_;
};

}  // namespace tetopath::osl::frontend
