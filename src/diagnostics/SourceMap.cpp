#include <vix/diagnostics/SourceMap.hpp>

#include <limits>

namespace vix::diagnostics
{
  namespace
  {
    bool add_checked(std::size_t base, std::size_t offset, std::size_t &result)
    {
      if (offset > std::numeric_limits<std::size_t>::max() - base) return false;
      result = base + offset;
      return true;
    }
  }

  bool remap_location(SourceLocation &location,
                      const std::vector<SourceMapping> &mappings)
  {
    if (!location.line || *location.line == 0 || location.original) return false;
    for (const auto &mapping : mappings)
    {
      if (mapping.from.empty() || mapping.to.empty() || mapping.lineCount == 0 ||
          mapping.fromLine == 0 || mapping.toLine == 0 ||
          mapping.fromColumn == 0 || mapping.toColumn == 0 ||
          location.file != mapping.from || *location.line < mapping.fromLine)
        continue;
      const auto lineOffset = *location.line - mapping.fromLine;
      if (lineOffset >= mapping.lineCount) continue;
      std::size_t mappedLine = 0;
      if (!add_checked(mapping.toLine, lineOffset, mappedLine)) continue;
      auto mappedColumn = location.column;
      auto mappedEndColumn = location.endColumn;
      if (lineOffset == 0 && location.column)
      {
        if (*location.column < mapping.fromColumn) continue;
        std::size_t translated = 0;
        if (!add_checked(mapping.toColumn,
                         *location.column - mapping.fromColumn, translated)) continue;
        mappedColumn = translated;
        if (location.endColumn)
        {
          if (*location.endColumn < mapping.fromColumn) continue;
          if (!add_checked(mapping.toColumn,
                           *location.endColumn - mapping.fromColumn, translated)) continue;
          mappedEndColumn = translated;
        }
      }
      location.original = OriginalSourceLocation{
        location.file, location.line, location.column, location.endColumn};
      location.file = mapping.to;
      location.line = mappedLine;
      location.column = mappedColumn;
      location.endColumn = mappedEndColumn;
      // A backend excerpt describes the original source. The remapped source
      // may be virtual and have different content.
      location.sourceLine.reset();
      location.byteColumnsVerified = false;
      return true;
    }
    return false;
  }

  std::size_t remap_diagnostic(Diagnostic &diagnostic,
                               const std::vector<SourceMapping> &mappings)
  {
    std::size_t changed = 0;
    if (diagnostic.primary && remap_location(*diagnostic.primary, mappings)) ++changed;
    for (auto &related : diagnostic.related)
      if (remap_location(related.location, mappings)) ++changed;
    return changed;
  }
} // namespace vix::diagnostics
