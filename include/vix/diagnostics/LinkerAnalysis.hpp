#ifndef VIX_DIAGNOSTICS_LINKER_ANALYSIS_HPP
#define VIX_DIAGNOSTICS_LINKER_ANALYSIS_HPP

#include <vix/diagnostics/Diagnostic.hpp>

#include <string_view>

namespace vix::diagnostics
{
  [[nodiscard]] DiagnosticBatch analyze_linker_output(
      std::string_view output, std::size_t inputLimit = 1024 * 1024,
      DiagnosticLimits limits = {});
}

#endif
