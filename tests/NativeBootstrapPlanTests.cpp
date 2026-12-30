#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBootstrapPlan.hpp>
#include <vix/engine/BootstrapLauncher.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/GetNative.hpp>
#include <vix/env/Set.hpp>
#include <vix/env/Unset.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/PhysicalPath.hpp"
#include <cstdlib>
#include <fstream>
#include <iostream>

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
  std::string issue;
  const auto encoded = b::encode(*exported.plan, issue);
  require(encoded.has_value(), issue);
  const auto decoded = b::decode(*encoded);
  require(decoded.plan.has_value(), decoded.issue);
  require(b::encode(*decoded.plan, issue) == encoded, "bootstrap wire round trip changed ordered arguments or evidence");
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
