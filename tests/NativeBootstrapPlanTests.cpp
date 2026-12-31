#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBootstrapPlan.hpp>
#include <vix/engine/BootstrapLauncher.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/env/GetNative.hpp>
#include <vix/env/Set.hpp>
#include <vix/env/Unset.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/PhysicalPath.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>

namespace
{
  void require(bool condition, std::string_view reason)
  { if (!condition) { std::cerr << reason << '\n'; std::exit(1); } }
  void write(const std::filesystem::path &path, std::string_view value)
  { std::ofstream file(path, std::ios::binary); file << value; require(file.good(), "cannot write fixture"); }
}
int main()
{
  namespace e = vix::engine;
  namespace b = e::bootstrap;
  e::native::detail::CompilerToolQueryDirectory source, state;
  require(!source.path.empty() && !state.path.empty(), "cannot own isolated fixture directories");
  write(source.path / "vix.toml", "format=2\n[project]\nname=\"bootstrap-api\"\n[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\n");
  write(source.path / "main.cpp", "int main(){return 41;}\n");
  std::filesystem::create_directory(source.path / "nested");
  e::NativeBuildRequest request;
  request.projectRoot = source.path; request.stateDirectory = state.path;
  request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 1;
  const auto cold = e::Engine{}.build(request);
  require(cold.success(), cold.diagnostic);
  require(cold.plan.inputSnapshot.inheritedEnvironment.contains("CPATH"), "production planning did not capture inherited tool configuration");
  const auto locator = e::detail::source_relative_locator(source.path / "nested/../main.cpp", source.path, source.path);
  require(locator && b::path_to_utf8(*locator) == "nested/../main.cpp", "source locator lost parent/symlink semantics during relocation");
  const auto exported = b::export_native_plan(cold);
  require(exported.plan.has_value(), exported.issue);
  require(exported.plan->format == 3 && !exported.plan->lookupAccess.empty() &&
      exported.plan->lookupDirectories.size() == exported.plan->directories.size(),
      "native bootstrap plan lacks actual compiler and lookup evidence");
  const auto compilation = std::find_if(cold.plan.publications.begin(), cold.plan.publications.end(),
      [](const auto &publication) { return publication.compileObject; });
  require(compilation != cold.plan.publications.end() && exported.plan->steps.front().compileEvidence &&
      exported.plan->steps.front().compileEvidence->format == compilation->dependencyFormat,
      "native compile publication lost its actual dependency report role");
  auto legacy = *exported.plan; legacy.format = 2;
  for (auto &step : legacy.steps) step.compileEvidence.reset();
  const auto old = b::launch(legacy, source.path, state.path / "legacy-incomplete-evidence");
  require(!old.succeeded && old.issue.find("lacks actual dependency evidence") != std::string::npos &&
      !std::filesystem::exists(state.path / "legacy-incomplete-evidence"),
      "legacy native compilation was certified without actual dependency evidence");
  const auto records_file = [&](const b::Plan &plan, const std::filesystem::path &path) {
    return std::any_of(plan.inputs.begin(), plan.inputs.end(), [&](const auto &input) {
      return b::path_from_utf8(b::expand(input.path, source.path, state.path)) == path;
    });
  };
  require(cold.plan.compilerObservations != nullptr, "native compiler observations are missing");
  for (const auto &[path, identity] : *cold.plan.compilerObservations)
  {
    (void)identity;
    std::error_code error;
    if (std::filesystem::is_regular_file(path, error) && !error)
      require(records_file(*exported.plan, path), "bootstrap export dropped an observed compiler program input");
  }
  std::string issue;
  const auto encoded = b::encode(*exported.plan, issue);
  require(encoded.has_value(), issue);
  const auto decoded = b::decode(*encoded);
  require(decoded.plan.has_value(), decoded.issue);
  require(b::encode(*decoded.plan, issue) == encoded, "bootstrap wire round trip changed ordered arguments or evidence");

  // These additional observations exercise the export boundary independently
  // of the installed compiler layout. They are ordinary native file witnesses,
  // not an attestation that a particular compiler uses the fixture files.
  const auto toolDirectory = state.path / "tool inputs";
  std::filesystem::create_directory(toolDirectory);
  const auto backend = toolDirectory / "backend data";
  const auto candidate = toolDirectory / "not-yet-installed" / "backend";
  write(backend, "tool input A");
  auto observed = cold;
  auto witnesses = std::make_shared<std::map<std::filesystem::path, std::string>>(*cold.plan.compilerObservations);
  e::InputFingerprintSession fingerprints;
  for (const auto &path : {backend, candidate})
  {
    const auto witness = fingerprints.file_observation_identity(path);
    require(witness.has_value(), "cannot observe synthetic tool input");
    witnesses->emplace(path, *witness);
  }
  observed.plan.compilerObservations = witnesses;
  const auto withTools = b::export_native_plan(observed);
  require(withTools.plan.has_value(), withTools.issue);
  require(records_file(*withTools.plan, backend), "export dropped explicit compiler input bytes");
  require(std::any_of(withTools.plan->directories.begin(), withTools.plan->directories.end(), [&](const auto &directory) {
    return b::path_from_utf8(b::expand(directory.path, source.path, state.path)) == toolDirectory;
  }), "export dropped the namespace of an absent compiler search candidate");
  const auto backendTime = std::filesystem::last_write_time(backend);
  write(backend, "tool input B");
  std::filesystem::last_write_time(backend, backendTime);
  const auto changedTool = b::launch(*withTools.plan, source.path, state.path / "changed-tool");
  require(!changedTool.succeeded && changedTool.artifacts.empty() &&
      changedTool.issue.find("input identity mismatch") != std::string::npos,
      "changed compiler input was not rejected before bootstrap execution");
  write(backend, "tool input A");
  std::filesystem::last_write_time(backend, backendTime);
  std::filesystem::create_directory(candidate.parent_path());
  const auto changedSearch = b::launch(*withTools.plan, source.path, state.path / "changed-search");
  require(!changedSearch.succeeded && changedSearch.artifacts.empty() &&
      changedSearch.issue.find("namespace changed") != std::string::npos,
      "new compiler search candidate was not rejected before bootstrap execution");
  std::filesystem::remove(candidate.parent_path());
  const auto backendCopy = toolDirectory / "backend copy";
  const auto alias = toolDirectory / "driver alias";
  write(backendCopy, "tool input A");
  std::error_code symlinkError;
  std::filesystem::create_symlink(backend.filename(), alias, symlinkError);
  if (!symlinkError)
  {
    e::InputFingerprintSession aliasFingerprints;
    const auto witness = aliasFingerprints.file_observation_identity(alias, false);
    require(witness.has_value(), "cannot observe tool symlink");
    auto aliasWitnesses = std::make_shared<std::map<std::filesystem::path, std::string>>(*cold.plan.compilerObservations);
    aliasWitnesses->emplace(alias, *witness);
    auto aliasBuild = cold;
    aliasBuild.plan.inputSnapshot.toolFileObservations = aliasWitnesses;
    const auto aliasPlan = b::export_native_plan(aliasBuild);
    require(aliasPlan.plan.has_value(), aliasPlan.issue);
    require(records_file(*aliasPlan.plan, alias), "export dropped a snapshot-owned tool locator");
    std::filesystem::remove(alias);
    std::filesystem::create_symlink(backendCopy.filename(), alias);
    const auto changedAlias = b::launch(*aliasPlan.plan, source.path, state.path / "changed-alias");
    require(!changedAlias.succeeded && changedAlias.artifacts.empty() &&
        changedAlias.issue.find("namespace changed") != std::string::npos,
        "retargeted tool symlink with identical file bytes was accepted");
  }
  else
  {
    require(symlinkError == std::errc::operation_not_permitted || symlinkError == std::errc::permission_denied ||
        symlinkError == std::errc::function_not_supported,
        "unexpected tool symlink fixture error");
    std::cout << "tool symlink fixture: NOT RUN (filesystem capability unavailable)\n";
  }
  std::atomic<bool> stop{true};
  b::LaunchOptions options; options.stopRequested = &stop;
  const auto cancelled = b::launch(*exported.plan, source.path, state.path / "cancelled-launch", options);
  require(cancelled.cancelled && !cancelled.succeeded && cancelled.artifacts.empty() &&
      !std::filesystem::exists(state.path / "cancelled-launch"), "pre-cancelled launcher mutated storage or reported success");
  constexpr std::string_view literal = "-DVALUE=\"@source@/literal @build@ and @@\"";
  require(b::expand(b::escape_literal(literal), source.path, state.path) == literal,
      "literal command arguments were interpreted as root substitutions");
  auto incomplete = cold;
  incomplete.plan.configurationInputs.push_back({source.path / "absent.cfg", {}, true});
  require(b::export_native_plan(incomplete).issue.find("absent") != std::string::npos, "export silently dropped an absent configuration prerequisite");
  incomplete = cold;
  incomplete.execution.tasksSkipped = 1;
  require(b::export_native_plan(incomplete).issue.find("cold") != std::string::npos, "incomplete cold graph was exported");
  incomplete = cold;
  incomplete.plan.inheritedInputSnapshots.push_back(cold.plan.inputSnapshot);
  require(b::export_native_plan(incomplete).issue.find("inherited") != std::string::npos,
      "export silently dropped an inherited native snapshot");
  incomplete = cold;
  incomplete.plan.preparedInputSnapshots.push_back(std::make_shared<const e::native::NativeBuildInputSnapshot>(cold.plan.inputSnapshot));
  require(b::export_native_plan(incomplete).issue.find("inherited") != std::string::npos,
      "export silently dropped a prepared dependency input snapshot");
  const auto warm = e::Engine{}.build(request);
  require(warm.success() && warm.execution.tasksRun == 0, "unchanged native graph did unnecessary work");
  require(b::export_native_plan(warm).issue.find("cold") != std::string::npos, "cache-only graph lost prerequisite commands during export");

  // Unit contract, independent from the end-to-end CPATH admission check:
  // an observed name must distinguish absence, presence and an empty value.
  const auto name = "VIX_BOOTSTRAP_SNAPSHOT_TEST_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  require(!vix::env::get_native(name), "unit environment key must be operation-owned");
  auto snapshot = cold.plan.inputSnapshot;
  snapshot.inheritedEnvironment.emplace(name, e::sha256_hex("absent"));
  require(e::native::native_input_snapshot_matches(snapshot, issue), issue);
  require(!vix::env::set(name, "present"), "cannot set unit environment key");
  require(!e::native::native_input_snapshot_matches(snapshot, issue) && issue.find("inherited tool environment") != std::string::npos,
      "changed inherited environment passed snapshot validation");
  require(!vix::env::unset(name), "cannot retire unit environment key");
  require(e::native::native_input_snapshot_matches(snapshot, issue), issue);

  b::DirectoryBudget noEntries{0, 1024};
  require(!b::directory_identity(source.path, &noEntries), "directory entry budget was ignored");
  b::DirectoryBudget noBytes{1024, 0};
  require(!b::directory_identity(source.path, &noBytes), "directory byte budget was ignored");
  auto nested = *exported.plan;
  nested.steps.front().outputs.push_back(nested.steps.front().outputs.front() + "/child");
  require(b::validate(nested).find("collide") != std::string::npos, "file/directory producers were allowed to collide");
  auto casing = *exported.plan;
  casing.steps.front().outputs.push_back("case-A");
  casing.steps.front().outputs.push_back("case-a");
#ifdef _WIN32
  require(b::validate(casing).find("collide") != std::string::npos, "Windows output identity ignored path case");
#else
  require(b::validate(casing).empty(), "case-sensitive host lost distinct output names");
#endif
  std::cout << "bootstrap API, environment snapshots and bounded wire contracts: PASS\n";
}
