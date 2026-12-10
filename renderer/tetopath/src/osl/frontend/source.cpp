// tetopath — OSL source-management and diagnostics (design/65 §2, F0).
#include "osl/frontend/source.h"

#include <algorithm>
#include <utility>

namespace tetopath::osl::frontend {
namespace {

const char* severity_name(DiagnosticSeverity severity) {
  switch (severity) {
    case DiagnosticSeverity::kError: return "error";
    case DiagnosticSeverity::kWarning: return "warning";
    case DiagnosticSeverity::kNote: return "note";
  }
  return "error";
}

bool is_error(const Diagnostic& diagnostic) {
  return diagnostic.severity == DiagnosticSeverity::kError;
}

bool is_warning(const Diagnostic& diagnostic) {
  return diagnostic.severity == DiagnosticSeverity::kWarning;
}

}  // namespace

FileId SourceManager::add_file(std::string path, std::string text,
                               FileId included_from) {
  SourceFile file;
  file.id = static_cast<FileId>(files_.size());
  file.path = std::move(path);
  file.text = std::move(text);
  file.included_from = included_from;

  // Line 1 always starts at byte 0. `\r\n` keeps the `\r` as an ordinary
  // column character, while `\n` starts the next line.
  file.line_starts.push_back(0);
  for (size_t i = 0; i < file.text.size(); ++i) {
    if (file.text[i] == '\n')
      file.line_starts.push_back(static_cast<uint32_t>(i + 1));
  }

  files_.push_back(std::move(file));
  return files_.back().id;
}

const SourceFile* SourceManager::file(FileId id) const {
  if (id < 0 || static_cast<size_t>(id) >= files_.size()) return nullptr;
  return &files_[static_cast<size_t>(id)];
}

SourceFile* SourceManager::file(FileId id) {
  if (id < 0 || static_cast<size_t>(id) >= files_.size()) return nullptr;
  return &files_[static_cast<size_t>(id)];
}

SourceLocation SourceManager::location(FileId id, uint32_t offset) const {
  SourceLocation location;
  const SourceFile* source = file(id);
  if (!source) return location;

  const uint32_t size = static_cast<uint32_t>(source->text.size());
  if (offset > size) offset = size;

  // Last line start <= offset.
  const std::vector<uint32_t>& starts = source->line_starts;
  auto it = std::upper_bound(starts.begin(), starts.end(), offset);
  const size_t line_index = static_cast<size_t>(it - starts.begin()) - 1;

  location.file = id;
  location.offset = offset;
  location.line = static_cast<uint32_t>(line_index + 1);
  location.column = offset - starts[line_index] + 1;
  return location;
}

SourceSpan SourceManager::span(FileId id, uint32_t begin, uint32_t end) const {
  SourceSpan span;
  span.begin = location(id, begin);
  span.end = location(id, end < begin ? begin : end);
  return span;
}

std::string SourceManager::format_location(
    const SourceLocation& location) const {
  if (!location.valid()) return "<unknown>";
  const SourceFile* source = file(location.file);
  const std::string path = source ? source->path : "<unknown>";
  return path + ":" + std::to_string(location.line) + ":" +
         std::to_string(location.column);
}

void SourceManager::clear() { files_.clear(); }

size_t SourceManager::line_count(FileId id) const {
  const SourceFile* source = file(id);
  if (!source) return 0;
  return source->line_starts.size();
}

std::string Diagnostic::format(const SourceManager& sources) const {
  std::string out;
  if (span.begin.valid()) out = sources.format_location(span.begin) + ": ";
  out += severity_name(severity);
  out += ": ";
  out += message;
  if (!code.empty()) out += " [" + code + "]";
  return out;
}

bool IncludeStack::pop() {
  if (frames_.empty()) return false;
  frames_.pop_back();
  return true;
}

const IncludeFrame* IncludeStack::top() const {
  if (frames_.empty()) return nullptr;
  return &frames_.back();
}

bool IncludeStack::contains(FileId file) const {
  for (const IncludeFrame& frame : frames_) {
    if (frame.file == file) return true;
  }
  return false;
}

void DiagnosticSink::report(Diagnostic diagnostic) {
  diagnostics_.push_back(std::move(diagnostic));
}

void DiagnosticSink::error(const SourceSpan& span, std::string code,
                           std::string message) {
  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::kError;
  diagnostic.span = span;
  diagnostic.code = std::move(code);
  diagnostic.message = std::move(message);
  report(std::move(diagnostic));
}

void DiagnosticSink::warning(const SourceSpan& span, std::string code,
                             std::string message) {
  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::kWarning;
  diagnostic.span = span;
  diagnostic.code = std::move(code);
  diagnostic.message = std::move(message);
  report(std::move(diagnostic));
}

void DiagnosticSink::note(const SourceSpan& span, std::string code,
                          std::string message) {
  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::kNote;
  diagnostic.span = span;
  diagnostic.code = std::move(code);
  diagnostic.message = std::move(message);
  report(std::move(diagnostic));
}

bool DiagnosticSink::has_errors() const {
  return std::any_of(diagnostics_.begin(), diagnostics_.end(), is_error);
}

size_t DiagnosticSink::error_count() const {
  return static_cast<size_t>(
      std::count_if(diagnostics_.begin(), diagnostics_.end(), is_error));
}

size_t DiagnosticSink::warning_count() const {
  return static_cast<size_t>(
      std::count_if(diagnostics_.begin(), diagnostics_.end(), is_warning));
}

std::string DiagnosticSink::format(const SourceManager& sources) const {
  std::string out;
  for (const Diagnostic& diagnostic : diagnostics_) {
    if (!out.empty()) out += "\n";
    out += diagnostic.format(sources);
  }
  return out;
}

}  // namespace tetopath::osl::frontend
