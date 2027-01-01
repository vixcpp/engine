#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeTestInvocation.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/Get.hpp>
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <string>
#include <tuple>
#include <iostream>
#include <stdexcept>

namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message)
  {
    if (!value) throw std::runtime_error(message);
  }

  void host_command_contract(const char *executable)
  {
    const std::string declaration = R"(format=2
targets=[]
[project]
name="host-command-tests"
[[tests]]
name="host-check"
command=["host-tool", "--host-command-fixture"]
arguments=["literal ; $<CONFIG>", ""]
environment={VIX_HOST_COMMAND_TEST="observed", VIX_HOST_COMMAND_EXIT="17"}
expected-exit-code=17
timeout-ms=5000
run-serial=true
)";
    auto parsed = n::parse_native_manifest_text(declaration, "virtual-host-tests.toml");
    require(parsed.valid() && n::validate_native_project(*parsed.value).valid(), "valid host command was rejected");
    auto registration = parsed.value->tests.front();
    const auto features = n::configure_native_features(*parsed.value);
    require(features.valid() && features.project->tests.size() == 1, "feature projection discarded a target-free test");
    for (const auto &extra : {"target=\"app\"\n", "target=\"\"\n", "runner=[]\n"})
    {
      const auto invalid = n::parse_native_manifest_text(declaration + extra);
      require(!invalid.valid() && invalid.issues.front().fieldPath == "tests[0].command", "conflicting host invocation was accepted");
    }
    for (const auto &replacement : {"[]", "42", "[\"tool\",42]"})
    {
      auto invalidText = declaration;
      const auto from = invalidText.find("[\"host-tool\", \"--host-command-fixture\"]");
      invalidText.replace(from, std::string_view{"[\"host-tool\", \"--host-command-fixture\"]"}.size(), replacement);
      const auto invalid = n::parse_native_manifest_text(invalidText);
      require(!invalid.valid() && invalid.issues.front().fieldPath.starts_with("tests[0].command"), "malformed host command was accepted");
    }
    auto oldFormat = declaration;
    oldFormat.replace(0, std::string_view{"format=2"}.size(), "format=1");
    require(!n::parse_native_manifest_text(oldFormat).valid(), "format1 accepted a new command field");
    for (const auto &command : std::vector<std::vector<std::string>>{
        {""}, {std::string{"a\0b", 3}}, {std::string(65537, 'x')},
        std::vector<std::string>(257, "x"), std::vector<std::string>(17, std::string(65536, 'x'))})
    {
      parsed.value->tests.front().command = command;
      require(!n::validate_native_project(*parsed.value).valid(), "invalid command model passed validation");
      require(!n::resolve_native_test_invocation(parsed.value->tests.front(), {}, {}).valid(), "invalid independent command binding was accepted");
    }
    parsed.value->tests.front() = registration;
    parsed.value->tests.front().kind = n::NativeTestKind::compile_pass;
    require(!n::validate_native_project(*parsed.value).valid(), "host command bypassed an owned compiler check");
    auto bound = registration;
    bound.arguments = {"literal"};
    bound.artifactArguments = {{0, "first"}, {2, "second"}};
    const auto invocation = n::resolve_native_test_invocation(bound, {},
        {{"first", std::filesystem::path{u8"virtual sources/\u03a9.o"}}, {"second", "virtual second.a"}});
    require(invocation.valid() && invocation.arguments.size() == 5 &&
        invocation.arguments[2] == "virtual sources/\xCE\xA9.o" &&
        invocation.arguments[3] == "literal" && invocation.arguments[4] == "virtual second.a", "host artifact arguments lost their declared order");
    bound.command.clear(); bound.arguments.clear();
    require(invocation.arguments.front() == "host-tool", "returned command data borrowed registration storage");
    const auto bytes = std::filesystem::absolute(executable).u8string();
    registration.command.front() = std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    vix::engine::Options options;
    options.jobs = 1;
    vix::engine::BuildTask task;
    task.id = "standalone-host-command";
    task.command = n::make_native_test_arguments(registration, {});
    task.environment = registration.environment;
    task.expectedExitCode = registration.expectedExitCode;
    task.inheritEnvironment = false;
    options.tasks.push_back(std::move(task));
    const auto executed = vix::engine::Engine{}.execute(options);
    require(executed.success() && executed.tasksRun == 1 && executed.taskResults.front().exitCode == 17,
        "independent Engine did not execute the host command with its normal-exit policy");
  }
}
constexpr auto manifest = R"(format=2
[project]
name="test-registration"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[tests]]
name="literal"
target="app"
arguments=["child", "", "with space", "semi;colon", "$<CONFIG>", "\nleading"]
environment={VIX_NATIVE_TEST_VALUE="; $<CONFIG> with space", VIX_NATIVE_TEST_EMPTY=""}
)";
int main(int argc, char **argv)
{
  if (argc > 1 && std::string_view{argv[1]} == "--host-command-fixture")
  {
    if (argc != 4 || std::string_view{argv[2]} != "literal ; $<CONFIG>" || std::string_view{argv[3]} != "") return 221;
    const auto value = vix::env::get("VIX_HOST_COMMAND_TEST");
    const auto code = vix::env::get("VIX_HOST_COMMAND_EXIT");
    return value && value.value() == "observed" && code && code.value() == "17" ? 17 : 222;
  }
  if (argc > 1 && std::string_view{argv[1]} == "--fixture-runner")
  {
    if (argc < 4 || std::string_view{argv[2]} != "runner; $<CONFIG> with space") return 222;
    vix::engine::process::Command child;
    child.argv.assign(argv + 3, argv + argc);
    const auto observed = vix::engine::process::execute(child);
    std::cout << "owned runner reached child\n" << observed.output;
    return observed.started ? observed.exitCode : 223;
  }
  if (argc > 1)
  {
    const std::vector<std::string> expected{"child", "", "with space", "semi;colon", "$<CONFIG>", "\nleading"};
    if (static_cast<std::size_t>(argc - 1) != expected.size()) return 11;
    for (int index = 1; index < argc; ++index)
      if (argv[index] != expected[static_cast<std::size_t>(index - 1)]) return 12;
    const auto value = vix::env::get("VIX_NATIVE_TEST_VALUE");
    const auto empty = vix::env::get("VIX_NATIVE_TEST_EMPTY");
    const auto missing = vix::env::get("VIX_NATIVE_TEST_MISSING");
    return value && value.value() == "; $<CONFIG> with space" && empty && empty.value().empty() && !missing ? 0 : 13;
  }
  host_command_contract(argv[0]);
  const auto parsed = n::parse_native_manifest_text(manifest, "virtual-tests.toml");
  assert(parsed.valid() && n::validate_native_project(*parsed.value).valid());
  const auto registration = parsed.value->tests.front();
  assert(registration.arguments.size() == 6 && registration.environment.size() == 2);
  const auto runner = n::parse_native_manifest_text(std::string{manifest} + "runner=[\"harness\",\"literal argument\"]\n");
  assert(runner.valid() && n::validate_native_project(*runner.value).valid());
  assert(runner.value->tests.front().runner == std::vector<std::string>({"harness", "literal argument"}));
  const auto emptyRunner = n::parse_native_manifest_text(std::string{manifest} + "runner=[]\n");
  assert(emptyRunner.valid() && emptyRunner.value->tests.front().runner.empty());
  const auto invalidRunnerEntry = n::parse_native_manifest_text(std::string{manifest} + "runner=[\"harness\",17]\n", "runner.toml");
  assert(!invalidRunnerEntry.valid() && invalidRunnerEntry.issues.front().code == n::ParseErrorCode::wrong_type &&
      invalidRunnerEntry.issues.front().fieldPath == "tests[0].runner[1]" && invalidRunnerEntry.issues.front().location);
  const auto timed = n::parse_native_manifest_text(std::string{manifest} + "timeout-ms=2500\nexpected-exit-code=17\n");
  assert(timed.valid() && n::validate_native_project(*timed.value).valid());
  assert(timed.value->tests.front().timeout == std::chrono::milliseconds{2500});
  assert(timed.value->tests.front().expectedExitCode == 17);
  const auto unlimited = n::parse_native_manifest_text(std::string{manifest} + "timeout-ms=0\n");
  assert(unlimited.valid() && unlimited.value->tests.front().timeout == std::chrono::milliseconds{0});
  for (const auto &[field, value, code] : {
      std::tuple{"timeout-ms", "-1", n::ParseErrorCode::invalid_value},
      std::tuple{"timeout-ms", "1.5", n::ParseErrorCode::wrong_type},
      std::tuple{"timeout-ms", "\"500\"", n::ParseErrorCode::wrong_type},
      std::tuple{"runner", "17", n::ParseErrorCode::wrong_type},
      std::tuple{"expected-exit-code", "-1", n::ParseErrorCode::invalid_value},
      std::tuple{"expected-exit-code", "256", n::ParseErrorCode::invalid_value},
      std::tuple{"expected-exit-code", "true", n::ParseErrorCode::wrong_type}})
  {
    const auto rejected = n::parse_native_manifest_text(std::string{manifest} + field + "=" + value + "\n", "invalid-tests.toml");
    assert(!rejected.valid() && rejected.issues.front().code == code);
    assert(rejected.issues.front().fieldPath == "tests[0]." + std::string{field});
    assert(rejected.issues.front().location && rejected.issues.front().location->source == "invalid-tests.toml");
  }
  vix::engine::Options options;
  options.jobs = 2;
  for (const auto &name : {"first", "second"})
  {
    vix::engine::BuildTask task;
    task.id = name;
    task.command = n::make_native_test_arguments(registration, std::filesystem::absolute(argv[0]));
    task.environment = registration.environment;
    task.inheritEnvironment = false;
    options.tasks.push_back(std::move(task));
  }
  // The common model and Engine executor need neither CLI nor a new runner.
  const auto executed = vix::engine::Engine{}.execute(options);
  assert(executed.success() && executed.tasksRun == 2);
  for (const auto &result : executed.taskResults) assert(result.exitCode == 0);
  auto wrapped = registration;
  wrapped.runner = {std::filesystem::absolute(argv[0]).string(), "--fixture-runner", "runner; $<CONFIG> with space"};
  options.tasks.resize(1);
  options.tasks.front().command = n::make_native_test_arguments(wrapped, std::filesystem::absolute(argv[0]));
  wrapped.runner.clear(); wrapped.arguments.clear();
  const auto throughRunner = vix::engine::Engine{}.execute(options);
  assert(throughRunner.success() && throughRunner.tasksRun == 1 &&
      throughRunner.taskResults.front().output.find("owned runner reached child") != std::string::npos);
  wrapped.runner = {"/vix-test-runner-that-does-not-exist"};
  options.tasks.front().command = n::make_native_test_arguments(wrapped, std::filesystem::absolute(argv[0]));
  options.tasks.front().expectedExitCode = 127;
  const auto missingRunner = vix::engine::Engine{}.execute(options);
  assert(!missingRunner.success()); // A launch failure is not an expected normal exit.
  const auto virtualPath = std::filesystem::path{u8"virtual sources/\u00e9 \u03bb.exe"};
  const auto virtualArguments = n::make_native_test_arguments(registration, virtualPath);
  const auto virtualBytes = virtualPath.u8string();
  assert(virtualArguments.front() == std::string(reinterpret_cast<const char *>(virtualBytes.data()), virtualBytes.size()) &&
      virtualArguments.size() == registration.arguments.size() + 1);
  for (const auto &[from, to, field, code] : {
      std::tuple{"format=2", "format=1", "tests[0].arguments", n::ParseErrorCode::unknown_field},
      std::tuple{"arguments=[", "arguments=42\nunused=[", "tests[0].arguments", n::ParseErrorCode::wrong_type},
      std::tuple{"environment={", "environment=42\nunused={", "tests[0].environment", n::ParseErrorCode::wrong_type},
      std::tuple{"VIX_NATIVE_TEST_EMPTY=\"\"", "VIX_NATIVE_TEST_EMPTY=42", "tests[0].environment.VIX_NATIVE_TEST_EMPTY", n::ParseErrorCode::wrong_type}})
  {
    auto text = std::string{manifest};
    text.replace(text.find(from), std::string_view{from}.size(), to);
    // Unknown-key validation runs before values; retain only the test field
    // whose type is deliberately invalid in these two fixtures.
    if (const auto unused = text.find("\nunused="); unused != std::string::npos)
      text.erase(unused);
    const auto rejected = n::parse_native_manifest_text(text, "virtual-invalid.toml");
    assert(!rejected.valid() && rejected.issues.front().code == code && rejected.issues.front().fieldPath == field);
  }
  auto project = *parsed.value;
  const auto invalid = [&] { const auto result = n::validate_native_project(project); return !result.valid() && result.issues.front().code == n::ProjectValidationCode::invalid_test; };
  project.tests.push_back(project.tests.front()); assert(invalid()); project.tests.pop_back();
  project.format = 1; assert(invalid()); project.format = 2;
  project.tests.front().arguments.push_back(std::string{"a\0b", 3}); assert(invalid());
  project.tests.front() = registration;
  for (const auto &name : {"", "1INVALID", "BAD=NAME", "WITH SPACE", "NON-PORTABLE"})
  {
    project.tests.front().environment.emplace_back(name, "value"); assert(invalid());
    project.tests.front() = registration;
  }
  project.tests.front().environment.emplace_back("vix_native_test_value", "collision"); assert(invalid());
  project.tests.front() = registration;
  project.tests.front().environment.front().second = std::string{"a\0b", 3}; assert(invalid());
  project.tests.front() = registration;
  project.tests.front().timeout = std::chrono::milliseconds{-1}; assert(invalid());
  project.tests.front() = registration;
  project.tests.front().expectedExitCode = 256; assert(invalid());
  project.tests.front() = registration;
  project.tests.front().runner = {""}; assert(invalid());
  project.tests.front().runner = {std::string{"a\0b", 3}}; assert(invalid());
  project.tests.front().runner = {std::string(65537, 'a')}; assert(invalid());
  project.tests.front().runner = std::vector<std::string>(257, "argument"); assert(invalid());
  project.tests.front().runner = std::vector<std::string>(17, std::string(65536, 'a')); assert(invalid());
  project.tests.front() = registration;
  project.tests.front().runner = {"harness"}; project.format = 1; assert(invalid()); project.format = 2;
  project.tests.front().kind = n::NativeTestKind::compile_fail;
  project.tests.front().arguments.clear(); project.tests.front().expectedDiagnostic = "required source error";
  project.targets.front().defaultBuild = false;
  const auto invalidNegativeRunner = n::validate_native_project(project);
  assert(!invalidNegativeRunner.valid() && std::any_of(invalidNegativeRunner.issues.begin(), invalidNegativeRunner.issues.end(), [](const auto &issue) {
    return issue.subject == "literal.runner";
  }));
  assert(n::validate_native_project(*parsed.value).valid());
  auto legacy = *parsed.value;
  legacy.format = 1;
  legacy.tests = {{"legacy", "app"}, {"legacy", "app"}};
  assert(n::validate_native_project(legacy).valid());
}
