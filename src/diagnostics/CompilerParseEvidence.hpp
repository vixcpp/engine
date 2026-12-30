#ifndef VIX_DIAGNOSTICS_COMPILER_PARSE_EVIDENCE_HPP
#define VIX_DIAGNOSTICS_COMPILER_PARSE_EVIDENCE_HPP

#include <vix/diagnostics/ClangGccParser.hpp>
#include <vix/diagnostics/Diagnostic.hpp>
#include <string_view>

namespace vix::diagnostics::detail
{
  // One original byte range per returned error, in the same order. Parsing
  // records these ranges before ANSI removal or presentation-context assembly.
  // Public compatibility parser results and their raw text remain unchanged.
  BoundedParseResult parse_compiler_evidence(std::string_view output,
      BoundedParseLimits limits, std::vector<EvidenceReference> &evidence);
}

#endif
