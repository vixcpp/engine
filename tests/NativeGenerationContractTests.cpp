#include <vix/engine/NativeGeneration.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <tuple>
namespace n = vix::engine::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  constexpr auto text = R"(format=2
[project]
name="generation-contract"
[[generators]]
name="schema"
tool={executable="nonexistent-program-never-run-by-parser"}
arguments=["literal value with spaces", "{input:0}", "{output:0}", "{output:1}"]
inputs=["schema input.txt"]
outputs=["api/generated.hpp", "generated.cpp"]
environment={MODE="", OTHER="literal"}
inherit-environment=["PATH"]
working-directory="private work"
timeout-ms=1000
[[targets]]
name="app"
kind="executable"
generated-sources=[{generator="schema",output="generated.cpp"}]
generated-includes=[{generator="schema",path="api",visibility="private"}]
)";
  bool has_issue(const n::NativeProject &project, std::string_view expected)
  {
    const auto result = n::validate_native_project(project);
    return std::any_of(result.issues.begin(), result.issues.end(), [&](const auto &issue) {
      return issue.code == n::ProjectValidationCode::invalid_generator &&
          issue.message.find(expected) != std::string::npos;
    });
  }
}
int main()
{
  n::NativeToolchainIdentity candidate; candidate.compilerFamily = "clang";
  for (const auto *target : {"x86_64-unknown-linux-android", "aarch64-none-linux-android21", "wasm32-wasi", "x86_64-linux-gnux32", "x86_64-linuxfake-gnu"})
  {
    candidate.compilerTarget = target;
    require(!n::native_linux_host_toolchain_compatible(candidate), "incompatible target was accepted for automatic host execution");
  }
  const auto parsed = n::parse_native_manifest_text(text, "virtual-manifest");
  require(parsed.valid(), "generator manifest did not parse");
  const auto project = *parsed.value;
  require(n::has_native_generation(project) && n::validate_native_project(project).valid(),
      "valid generated-only compilation declarations were rejected");
  require(project.generators.front().arguments.front() == "literal value with spaces" &&
      project.generators.front().environment.front().second.empty() && project.generators.front().timeout.count() == 1000,
      "parsing lost literal argv, empty environment values or timeout");
  auto changed = project; changed.format = 1;
  require(has_issue(changed, "require format 2"), "format-1 in-memory generator declarations were accepted");
  changed = project; changed.generators.front().outputs = {"Header.hpp", "header.hpp"};
  require(has_issue(changed, "portable relative"), "case-colliding outputs were accepted");
  changed = project; changed.generators.front().outputs = {"../escape"};
  require(has_issue(changed, "portable relative"), "escaping output path was accepted");
  for (const auto *name : {"CONIN$", "conout$", "COM\xc2\xb9.hpp", "Lpt\xc2\xb2.cpp"})
  {
    changed = project; changed.generators.front().outputs.front() = name;
    require(has_issue(changed, "portable relative"), "reserved Windows output device was accepted");
  }
  changed = project; changed.generators.front().arguments = {"{input:4}"};
  require(has_issue(changed, "placeholder"), "out-of-range generated input binding was accepted");
  changed = project; changed.generators.front().inputs.front().path = "../escape";
  require(has_issue(changed, "project-relative"), "escaping source input was accepted");
  changed = project; changed.generators.front().inputs.front().path = ".vix/derived";
  require(has_issue(changed, "outside build state"), "build-state input was admitted as an upstream source");
  changed = project; changed.targets.front().generatedSources.front().output = "unknown.cpp";
  require(has_issue(changed, "declared generator output"), "missing generated source producer was accepted");
  const auto unbound = n::plan_native_generation(changed, {}, std::filesystem::current_path(), "app");
  require(!unbound.valid() && unbound.selection.issues.front().find("declared generator output") != std::string::npos,
      "independent generation planning bypassed semantic output validation");
  changed = project; changed.targets.front().generatedSources.front().output = "api/generated.hpp";
  require(has_issue(changed, "explicit target language"), "a generated header was implicitly compiled as a precompiled-header payload");
  changed.targets.front().language = n::NativeLanguage::cxx;
  require(n::validate_native_project(changed).valid(), "explicit generated-header translation unit was rejected");
  changed = project; changed.targets.front().generatedIncludes.front().path = "absent";
  require(has_issue(changed, "contains no declared output"), "empty generated include root was accepted");
  changed = project; changed.generators.front().inheritedEnvironment.push_back("MODE");
  require(has_issue(changed, "distinct"), "ambiguous inherited and explicit environment values were accepted");
  changed = project; changed.generators.front().workingDirectory = "../outside";
  require(has_issue(changed, "owned workspace"), "escaping generator working directory was accepted");
  changed = project; changed.generators.front().dependencies = {"schema"};
  require(has_issue(changed, "cyclic"), "generator dependency cycle was accepted");
  changed = project; changed.generators.front().executable.clear(); changed.generators.front().hostTarget = "codegen";
  require(has_issue(changed, "host-tool executable"), "undeclared host tool was accepted");
  n::NativeTarget tool; tool.name = "codegen"; tool.kind = n::TargetKind::executable;
  tool.sources = {"codegen.cpp"}; tool.hostTool = true;
  changed.targets.push_back(tool);
  require(n::validate_native_project(changed).valid(), "valid host tool declaration was rejected");
  const auto graph = n::plan_native_generation(changed, {}, std::filesystem::current_path(), "app");
  require(graph.valid(), "host generator combined graph was not resolved");
  require(std::any_of(graph.selection.selected.begin(), graph.selection.selected.end(), [&](const auto &id) {
    const auto found = graph.hostNodes.find(id); return found != graph.hostNodes.end() && found->second == "codegen";
  }) && std::none_of(graph.selection.selected.begin(), graph.selection.selected.end(), [&](const auto &id) {
    const auto found = graph.targetNodes.find(id); return found != graph.targetNodes.end() && found->second == "codegen";
  }), "host generator graph selected the target executable instead of the host context");
  const auto defaultGraph = n::plan_native_generation(changed, {}, std::filesystem::current_path());
  require(defaultGraph.valid(), "default build independently selected a host-only tool");
  auto providerTargets = defaultGraph.targets;
  n::ResolvedNativeTarget foreign;
  foreign.buildName = "unrelated-package-target"; foreign.localName = "foreign";
  foreign.packageNodeId = "unrelated-package"; foreign.projectFormat = 2;
  foreign.sourceRoot = std::filesystem::current_path();
  foreign.target.name = "foreign"; foreign.target.sources = {"foreign.cpp"};
  providerTargets.push_back(std::move(foreign));
  const auto providerGraph = n::plan_native_generation(changed, providerTargets, std::filesystem::current_path());
  require(providerGraph.valid() && !providerGraph.selection.selected.contains("target:unrelated-package-target") &&
      !providerGraph.selection.selected.contains("target:codegen"),
      "resolved default preparation selected unrelated provider targets or host-only tools");
  const auto directHost = n::plan_native_generation(changed, {}, std::filesystem::current_path(), "codegen");
  require(!directHost.valid() && directHost.selection.issues.front().find("host-target reference") != std::string::npos,
      "direct target selection could execute a host tool using target options");
  auto independent = changed;
  n::NativeTarget plain; plain.name = "independent"; plain.sources = {"plain.cpp"};
  independent.targets.push_back(plain);
  const auto unrelated = n::plan_native_generation(independent, {}, std::filesystem::current_path(), "independent");
  require(unrelated.valid() && unrelated.selection.selected.size() == 1,
      "unrelated target eagerly selected generators or host tools");
  changed.targets.back().generatedIncludes = project.targets.front().generatedIncludes;
  require(has_issue(changed, "cyclic"), "host tool requiring its own generated header was accepted");
  changed = project; changed.features.push_back({"generation", {}, {}});
  changed.generators.front().requiresFeatures = {"generation"};
  require(!n::configure_native_features(changed).valid(), "active target silently lost a disabled generator");
  changed.enabledFeatures = {"generation"};
  require(n::configure_native_features(changed).valid(), "enabled conditional generator was rejected");
  for (const auto &[from, to, field] : {
      std::tuple{"tool={executable=\"nonexistent-program-never-run-by-parser\"}", "tool={executable=\"x\",host-target=\"y\"}", "generators[0].tool"},
      std::tuple{"timeout-ms=1000", "timeout-ms=-1", "generators[0].timeout-ms"},
      std::tuple{"timeout-ms=1000", "stdout-output=17", "generators[0].stdout-output"},
      std::tuple{"timeout-ms=1000", "stdout-output=\"\"", "generators[0].stdout-output"},
      std::tuple{"timeout-ms=1000", "when={}", "generators[0].when"},
      std::tuple{"working-directory=\"private work\"", "working-directory=17", "generators[0].working-directory"},
      std::tuple{"outputs=[\"api/generated.hpp\", \"generated.cpp\"]", "output=[\"generated.cpp\"]", "generators[0].output"}})
  {
    std::string invalid{text}; invalid.replace(invalid.find(from), std::string_view{from}.size(), to);
    const auto result = n::parse_native_manifest_text(invalid, "invalid-generator.toml");
    require(!result.valid() && result.issues.front().fieldPath == field && result.issues.front().location &&
        result.issues.front().location->source == "invalid-generator.toml", "invalid declaration lost its field/source diagnostic");
  }
  auto stdoutProject = *parsed.value;
  auto &stdoutGenerator = stdoutProject.generators.front();
  stdoutGenerator.arguments = {"{input:0}"};
  stdoutGenerator.stdoutOutput = stdoutGenerator.outputs.front();
  require(n::validate_native_project(stdoutProject).valid(), "declared generator stdout output was rejected");
  stdoutGenerator.stdoutOutput = "undeclared.txt";
  require(!n::validate_native_project(stdoutProject).valid(), "undeclared stdout output bypassed semantic validation");

}
