#ifndef VIX_DIAGNOSTICS_RUNTIME_ANALYSIS_HPP
#define VIX_DIAGNOSTICS_RUNTIME_ANALYSIS_HPP

#include <vix/diagnostics/SanitizerDiagnostic.hpp>

#include <optional>
#include <string_view>

namespace vix::diagnostics
{
  struct RuntimeEvidence
  {
    std::optional<int> exitCode;
    std::optional<int> terminationSignal;
    const ReportInspection *sanitizerReport{nullptr};
    std::optional<SanitizerKind> sanitizerKind;
    std::string_view stderrText;
  };

  // stderrText is untrusted program output. Only process status and a
  // separately corroborated report can establish a runtime event.
  [[nodiscard]] DiagnosticBatch analyze_runtime_evidence(
      const RuntimeEvidence &evidence, DiagnosticLimits limits = {});
}

#endif
