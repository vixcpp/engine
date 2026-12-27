#ifndef VIX_DIAGNOSTICS_SANITIZER_DIAGNOSTIC_HPP
#define VIX_DIAGNOSTICS_SANITIZER_DIAGNOSTIC_HPP
#include <vix/diagnostics/Diagnostic.hpp>
#include <vix/diagnostics/SanitizerEvidence.hpp>
#include <filesystem>
namespace vix::diagnostics
{
  // The caller must establish report provenance independently. Program
  // stdout/stderr alone must not be labeled as a corroborated report.
  DiagnosticBatch sanitizer_diagnostics(const ReportInspection &report,
                                         SanitizerKind kind,
                                         const std::filesystem::path &projectRoot = {});
}
#endif
