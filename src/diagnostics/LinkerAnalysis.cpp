#include <vix/diagnostics/LinkerAnalysis.hpp>
#include <vix/diagnostics/Catalog.hpp>

#include <algorithm>
#include <array>

namespace vix::diagnostics
{
  DiagnosticBatch analyze_linker_output(std::string_view output,
                                        std::size_t inputLimit,
                                        DiagnosticLimits limits)
  {
    struct Marker { std::string_view text; std::string_view identity; };
    static constexpr std::array markers{
      Marker{"undefined reference to", "linker.unresolved_symbol"},
      Marker{"undefined symbol:", "linker.unresolved_symbol"},
      Marker{"error LNK2019: unresolved external symbol", "linker.unresolved_symbol"},
      Marker{"error LNK2001: unresolved external symbol", "linker.unresolved_symbol"},
      Marker{"Undefined symbols for architecture", "linker.unresolved_symbol"},
      Marker{"multiple definition of", "linker.duplicate_symbol"},
      Marker{"duplicate symbol", "linker.duplicate_symbol"},
      Marker{"error LNK2005:", "linker.duplicate_symbol"},
      Marker{"collect2: error: ld returned", "linker.unrecognized"},
      Marker{"clang: error: linker command failed", "linker.unrecognized"},
      Marker{"ld.lld: error:", "linker.unrecognized"},
      Marker{"mold: error:", "linker.unrecognized"},
      Marker{"ld: error:", "linker.unrecognized"},
      Marker{"ld: symbol(s) not found", "linker.unrecognized"},
      Marker{"error LNK1120:", "linker.unrecognized"},
      Marker{"LINK : fatal error LNK", "linker.unrecognized"},
    };
    DiagnosticBatch batch;
    const auto bounded = output.substr(0, std::min(output.size(), inputLimit));
    batch.complete = bounded.size() == output.size();
    std::size_t cursor = 0;
    while (cursor < bounded.size() && batch.findings.size() < limits.findings)
    {
      const auto end = bounded.find('\n', cursor);
      auto line = bounded.substr(cursor, end == std::string_view::npos ?
        bounded.size() - cursor : end - cursor);
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      for (const auto &marker : markers)
      {
        if (line.find(marker.text) == std::string_view::npos) continue;
        Diagnostic finding;
        finding.identity = marker.identity;
        finding.category = Category::linker;
        finding.code = catalog_code(finding.identity, Category::linker);
        finding.origin = "linker";
        finding.basis = ClaimBasis::backend_reported;
        finding.title = line.size() <= limits.textBytes ? std::string(line) :
          "linker diagnostic exceeds presentation limit";
        if (line.size() > limits.textBytes) batch.complete = false;
        finding.evidence.push_back({"linker output", cursor, line.size(),
          line.size() <= limits.textBytes});
        if (!batch.add(std::move(finding), limits)) return batch;
        break;
      }
      if (end == std::string_view::npos) break;
      cursor = end + 1;
    }
    if (cursor < bounded.size() && batch.findings.size() >= limits.findings)
      batch.complete = false;
    return batch;
  }
}
