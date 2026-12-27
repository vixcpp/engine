#include <vix/diagnostics/RuntimeAnalysis.hpp>
#include <vix/diagnostics/Catalog.hpp>

#include <algorithm>
#include <csignal>

namespace vix::diagnostics
{
  DiagnosticBatch analyze_runtime_evidence(const RuntimeEvidence &evidence,
                                           DiagnosticLimits limits)
  {
    DiagnosticBatch batch;
    if (evidence.sanitizerReport && evidence.sanitizerKind &&
        evidence.sanitizerReport->status == ReportStatus::corroborated)
    {
      batch = sanitizer_diagnostics(*evidence.sanitizerReport, *evidence.sanitizerKind);
      if (!batch.findings.empty()) return batch;
      // A claimed report without a usable finding cannot erase an observed
      // process failure. Its interpretation is incomplete.
      batch.complete = false;
    }
    if (!evidence.terminationSignal &&
        (!evidence.exitCode || *evidence.exitCode == 0)) return batch;

    Diagnostic finding;
    finding.origin = "process";
    finding.category = Category::runtime;
    finding.basis = ClaimBasis::observed;
    if (evidence.terminationSignal)
    {
      finding.identity = "runtime.unrecognized";
      finding.title = "program terminated by signal " +
                      std::to_string(*evidence.terminationSignal);
      if (*evidence.terminationSignal == SIGABRT)
        finding.identity = "runtime.program_aborted";
#ifdef SIGSEGV
      else if (*evidence.terminationSignal == SIGSEGV)
        finding.identity = "runtime.segmentation_fault";
#endif
    }
    else
    {
      finding.identity = "runtime.unrecognized";
      finding.title = "program exited with status " +
                      std::to_string(*evidence.exitCode);
    }
    if (!evidence.stderrText.empty())
    {
      const auto retained = std::min(evidence.stderrText.size(), limits.textBytes);
      finding.evidence.push_back({"program stderr", 0, retained,
                                  retained == evidence.stderrText.size()});
      if (retained != evidence.stderrText.size()) batch.complete = false;
    }
    finding.code = catalog_code(finding.identity, Category::runtime);
    if (!batch.add(std::move(finding), limits)) batch.complete = false;
    return batch;
  }
}
