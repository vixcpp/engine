#ifndef VIX_ENGINE_MSVC_BOOTSTRAP_DEPENDENCY_PROBE_HPP
#define VIX_ENGINE_MSVC_BOOTSTRAP_DEPENDENCY_PROBE_HPP
#include <vix/engine/BootstrapRecipe.hpp>

namespace vix::engine::bootstrap::msvc
{
  // Substitute only the output roles of an Engine-owned compilation. Preserve
  // its source, ordered flags, macros and environment; no new compile policy.
  inline std::optional<RecipeProbe> dependency_probe(const Step &compilation,
      std::string id, std::string object, std::string report, std::string &issue)
  {
    issue.clear();
    if (!compilation.msvcArgumentFile || !compilation.machineOutput || compilation.linkImage || compilation.archiveOutput ||
        !compilation.compileEvidence || compilation.compileEvidence->format != CompilerDependencyFormat::msvc_source_dependencies ||
        compilation.outputs.size() != 2 || compilation.outputs.back() != compilation.compileEvidence->report)
    { issue = "MSVC bootstrap compilation requires a complete object/sourceDependencies pair"; return std::nullopt; }
    RecipeProbe probe; probe.kind = RecipeProbeKind::msvc_dependencies;
    probe.step = compilation; probe.step.id = std::move(id);
    probe.step.compileEvidence.reset(); probe.step.dependencies.clear(); probe.step.machineOutput = false;
    probe.step.outputs = {object, report}; probe.expected = report;
    probe.source = compilation.compileEvidence->source; probe.dependencyTarget = object;
    unsigned objects = 0, reports = 0;
    for (std::size_t index = 1; index < probe.step.arguments.size(); ++index)
    {
      auto &argument = probe.step.arguments[index];
      if (argument.starts_with("/Fo"))
      {
        if (argument != "/Fo@build@/" + escape_literal(compilation.outputs.front()))
        { issue = "MSVC bootstrap object option does not match its declared output"; return std::nullopt; }
        argument = "/Fo@build@/" + escape_literal(object); ++objects;
      }
      if (argument == "/sourceDependencies" && index + 1 < probe.step.arguments.size())
      {
        if (probe.step.arguments[index + 1] != "@build@/" + escape_literal(compilation.compileEvidence->report))
        { issue = "MSVC bootstrap report option does not match its declared output"; return std::nullopt; }
        probe.step.arguments[++index] = "@build@/" + escape_literal(report); ++reports;
      }
    }
    if (objects != 1 || reports != 1)
    { issue = "MSVC bootstrap compiler outputs cannot be mapped to an unambiguous probe"; return std::nullopt; }
    return probe;
  }
}
#endif
