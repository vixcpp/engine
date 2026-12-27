#include <vix/diagnostics/BuildAnalysis.hpp>
#include <vix/diagnostics/Catalog.hpp>
#include <vix/diagnostics/CompilerAnalysis.hpp>
#include <vix/diagnostics/LinkerAnalysis.hpp>

#include <algorithm>
#include <utility>

namespace vix::diagnostics
{
  DiagnosticBatch analyze_build_output(std::string_view output, bool failed)
  {
    auto compiler = analyze_compiler_output(output);
    auto linker = analyze_linker_output(output);
    if (!linker.findings.empty())
    {
      compiler.batch.complete = compiler.batch.complete && linker.complete;
      for (auto &finding : linker.findings)
        if (!compiler.batch.add(std::move(finding))) break;
    }
    if (!compiler.batch.findings.empty()) return std::move(compiler.batch);
    DiagnosticBatch batch;
    if (!failed) return batch;
    Diagnostic finding;
    finding.identity = "build.unrecognized";
    finding.code = std::string(fallback_entry(Category::build).code);
    finding.category = Category::build;
    finding.origin = "build backend";
    finding.basis = ClaimBasis::observed;
    finding.title = "Build failed";
    const auto retained = std::min(output.size(), DiagnosticLimits{}.textBytes);
    if (retained != 0)
      finding.notes.emplace_back(output.substr(0, retained));
    finding.evidence.push_back({"build output", 0, retained,
                                retained == output.size()});
    batch.complete = retained == output.size();
    if (!batch.add(std::move(finding))) batch.complete = false;
    return batch;
  }
}
