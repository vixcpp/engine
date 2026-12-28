#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/env/Get.hpp>
#include <cassert>
#include <filesystem>
#include <string>
#include <tuple>

namespace n = vix::engine::native;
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
  const auto parsed = n::parse_native_manifest_text(manifest, "virtual-tests.toml");
  assert(parsed.valid() && n::validate_native_project(*parsed.value).valid());
  const auto registration = parsed.value->tests.front();
  assert(registration.arguments.size() == 6 && registration.environment.size() == 2);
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
    task.command = {std::filesystem::absolute(argv[0]).string()};
    task.command.insert(task.command.end(), registration.arguments.begin(), registration.arguments.end());
    task.environment = registration.environment;
    task.inheritEnvironment = false;
    options.tasks.push_back(std::move(task));
  }
  // The common model and Engine executor need neither CLI nor a new runner.
  const auto executed = vix::engine::Engine{}.execute(options);
  assert(executed.success() && executed.tasksRun == 2);
  for (const auto &result : executed.taskResults) assert(result.exitCode == 0);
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
  assert(n::validate_native_project(*parsed.value).valid());
  auto legacy = *parsed.value;
  legacy.format = 1;
  legacy.tests = {{"legacy", "app"}, {"legacy", "app"}};
  assert(n::validate_native_project(legacy).valid());
}
