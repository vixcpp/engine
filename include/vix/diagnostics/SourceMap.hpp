#ifndef VIX_DIAGNOSTICS_SOURCE_MAP_HPP
#define VIX_DIAGNOSTICS_SOURCE_MAP_HPP

#include <vix/diagnostics/Diagnostic.hpp>

#include <string>
#include <vector>

namespace vix::diagnostics
{
  struct SourceMapping
  {
    std::string from;
    std::string to;
    std::size_t fromLine{1};
    std::size_t toLine{1};
    std::size_t lineCount{1};
    std::size_t fromColumn{1};
    std::size_t toColumn{1};
  };

  // Exact source identities are supplied by the caller. A mapping affects only
  // its declared line interval and retains backend coordinates in original.
  // No source file is read and unmatched or invalid mappings leave data intact.
  [[nodiscard]] bool remap_location(SourceLocation &location,
                                    const std::vector<SourceMapping> &mappings);
  [[nodiscard]] std::size_t remap_diagnostic(Diagnostic &diagnostic,
                                              const std::vector<SourceMapping> &mappings);
} // namespace vix::diagnostics

#endif
