#ifndef VIX_DIAGNOSTICS_BUILD_ANALYSIS_HPP
#define VIX_DIAGNOSTICS_BUILD_ANALYSIS_HPP

#include <vix/diagnostics/Diagnostic.hpp>

#include <string_view>

namespace vix::diagnostics
{
  // Analyze existing backend output. The caller supplies the process result;
  // output text alone cannot establish whether a build failed.
  [[nodiscard]] DiagnosticBatch analyze_build_output(std::string_view output,
                                                       bool failed);
}

#endif
