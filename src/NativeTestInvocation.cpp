#include <vix/engine/NativeTestInvocation.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <limits>
#include <stdexcept>

namespace vix::engine::native
{
  NativeTestSelection select_native_tests(std::span<const TestRegistration *const> registrations, const NativeSourcePlatform &platform)
  {
    NativeTestSelection result;
    if (registrations.size() > 65536)
    { result.issue = "native test eligibility supports at most 65536 registrations"; return result; }
    for (std::size_t index = 0; index < registrations.size(); ++index)
    {
      const auto *test = registrations[index];
      if (!test || test->operatingSystems.size() > native_operating_systems.size() || test->architectures.size() > native_architectures.size())
      { result.issue = "native test eligibility requires nonnull bounded platform declarations"; return result; }
      const auto eligible = test->operatingSystems.empty() && test->architectures.empty() ? std::optional<bool>{true} :
          native_source_group_matches({{}, test->operatingSystems, test->architectures}, platform);
      if (!eligible)
      { result.issue = "native test eligibility requires valid known execution-platform facts"; return result; }
      ( *eligible ? result.selected : result.excluded).push_back(index);
    }
    return result;
  }
  bool native_test_exit_is_skipped(const TestRegistration &registration, int exitCode) noexcept
  {
    return registration.kind == NativeTestKind::run && registration.expectedExitCode >= 0 &&
        registration.expectedExitCode <= 255 && registration.skipExitCode && *registration.skipExitCode >= 0 &&
        *registration.skipExitCode <= 255 && *registration.skipExitCode != registration.expectedExitCode &&
        exitCode == *registration.skipExitCode;
  }

  NativeTestDependencies make_native_test_dependencies(std::span<const TestRegistration *const> registrations)
  {
    NativeTestDependencies result;
    if (registrations.size() > 65536)
    { result.issue = "native test scheduling supports at most 65536 registrations"; return result; }
    for (const auto *registration : registrations)
      if (!registration || registration->kind != NativeTestKind::run)
      { result.issue = "native test scheduling requires nonnull run registrations"; return result; }
    result.dependencies.resize(registrations.size());
    std::vector<std::size_t> batch;
    auto previousSerial = registrations.size();
    for (std::size_t index = 0; index < registrations.size(); ++index)
    {
      auto &dependencies = result.dependencies[index];
      if (registrations[index]->runSerial)
      {
        if (!batch.empty()) { dependencies = std::move(batch); batch.clear(); }
        else if (previousSerial < registrations.size()) dependencies.push_back(previousSerial);
        previousSerial = index;
      }
      else
      {
        if (previousSerial < registrations.size()) dependencies.push_back(previousSerial);
        batch.push_back(index);
      }
    }
    return result;
  }
  namespace
  {
    std::string path_text(const std::filesystem::path &path)
    {
      const auto bytes = path.u8string();
      return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    }
  }
  std::vector<std::string> make_native_test_arguments(
      const TestRegistration &registration, const std::filesystem::path &executable)
  {
    if (!registration.artifactArguments.empty())
      throw std::invalid_argument("test artifact arguments require resolved artifact bindings");
    auto invocation = resolve_native_test_invocation(registration, executable, {});
    if (!invocation.valid()) throw std::invalid_argument(invocation.issue);
    return std::move(invocation.arguments);
  }

  NativeTestInvocation resolve_native_test_invocation(const TestRegistration &registration,
      const std::filesystem::path &executable, const std::map<std::string, std::filesystem::path> &artifacts)
  {
    NativeTestInvocation result;
    const auto fail = [&](std::string issue) {
      result.arguments.clear(); result.issue = std::move(issue); return result;
    };
    if (registration.kind != NativeTestKind::run)
      return fail("only run tests have program argument invocations");
    if (registration.artifactArguments.size() > 256 ||
        registration.arguments.size() > std::numeric_limits<std::size_t>::max() - registration.artifactArguments.size())
      return fail("test artifact arguments exceed their binding budget");
    const auto size = registration.arguments.size() + registration.artifactArguments.size();
    if (!registration.command.empty())
    {
      if (!registration.target.empty() || !registration.runner.empty() || registration.command.front().empty() ||
          registration.command.size() > 256)
        return fail("test command requires a nonempty tool without target or runner, and at most 256 argv entries");
      std::size_t bytes = 0;
      for (const auto &argument : registration.command)
      {
        if (argument.size() > 65536 || argument.size() > 1024 * 1024 - bytes || argument.find('\0') != std::string::npos)
          return fail("test command entries must be NUL-free, at most 64 KiB each and at most 1 MiB in total");
        bytes += argument.size();
      }
      result.arguments = registration.command;
    }
    else
    {
      if (executable.empty() || executable.native().size() > 65536)
        return fail("test executable path must be nonempty and at most 64 KiB");
      std::string program;
      try { program = path_text(executable); }
      catch (const std::filesystem::filesystem_error &) { return fail("test executable path cannot be represented as UTF-8"); }
      if (program.size() > 65536 || program.find('\0') != std::string::npos)
        return fail("test executable path must be NUL-free and at most 64 KiB in UTF-8");
      result.arguments = registration.runner;
      result.arguments.push_back(std::move(program));
    }
    std::size_t boundBytes = 0;
    std::map<std::uint32_t, std::string> bound;
    for (const auto &reference : registration.artifactArguments)
    {
      if (reference.position >= size || bound.contains(reference.position))
        return fail("test artifact argument positions must be distinct and within the final program argument list");
      const auto found = artifacts.find(reference.target);
      if (reference.target.empty() || reference.target.find('\0') != std::string::npos || found == artifacts.end() || found->second.empty())
        return fail("test artifact argument has no built artifact binding: " + reference.target);
      if (found->second.native().size() > 65536)
        return fail("test artifact argument path exceeds 64 KiB");
      std::string path;
      try { path = path_text(found->second); }
      catch (const std::filesystem::filesystem_error &) { return fail("test artifact argument path cannot be represented as UTF-8"); }
      if (path.find('\0') != std::string::npos) return fail("test artifact argument path contains NUL");
      if (path.size() > 65536 || path.size() > 1024 * 1024 - boundBytes)
        return fail("test artifact argument paths exceed their 64 KiB per-path or 1 MiB total binding budget");
      boundBytes += path.size();
      bound.emplace(reference.position, std::move(path));
    }
    auto literal = registration.arguments.begin();
    auto reference = bound.begin();
    for (std::size_t index = 0; index < size; ++index)
      if (reference != bound.end() && reference->first == index)
      { result.arguments.push_back(std::move(reference->second)); ++reference; }
      else result.arguments.push_back(*literal++);
    return result;
  }
}
