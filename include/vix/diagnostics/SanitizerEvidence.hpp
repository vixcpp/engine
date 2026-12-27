#ifndef VIX_DIAGNOSTICS_SANITIZER_EVIDENCE_HPP
#define VIX_DIAGNOSTICS_SANITIZER_EVIDENCE_HPP

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace vix::diagnostics
{
  enum class SanitizerKind { address, undefined, thread };
  enum class ReportStatus
  {
    corroborated, missing, mismatched, stale, malformed, oversized,
    unsafe_artifact, io_failure, unsupported
  };

  struct ReportSpan
  {
    std::size_t offset{0};
    std::size_t length{0};
  };

  struct ReportInspection
  {
    ReportStatus status{ReportStatus::missing};
    std::string evidence; // one bounded copy, never repeated in each finding
    std::vector<ReportSpan> findings;
    bool complete{true};
  };

} // namespace vix::diagnostics

#endif
