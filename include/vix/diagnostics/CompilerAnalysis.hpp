#ifndef VIX_DIAGNOSTICS_COMPILER_ANALYSIS_HPP
#define VIX_DIAGNOSTICS_COMPILER_ANALYSIS_HPP

#include <vix/diagnostics/ClangGccParser.hpp>
#include <vix/diagnostics/Diagnostic.hpp>

#include <string_view>
#include <vector>

namespace vix::diagnostics
{
  struct CompilerAnalysisOptions
  {
    BoundedParseLimits parseLimits{};
    DiagnosticLimits diagnosticLimits{};
  };

  struct CompilerAnalysis
  {
    DiagnosticBatch batch;
    // The parsed backend findings remain available to compatibility adapters.
    // Each element corresponds to the finding at the same index in batch.
    std::vector<CompilerError> errors;
  };

  [[nodiscard]] CompilerAnalysis analyze_compiler_output(
      std::string_view output, CompilerAnalysisOptions options = {});
} // namespace vix::diagnostics

#endif
