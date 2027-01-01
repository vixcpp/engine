#ifndef VIX_ENGINE_NATIVE_TEST_INVOCATION_HPP
#define VIX_ENGINE_NATIVE_TEST_INVOCATION_HPP

#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace vix::engine::native
{
  struct NativeSourcePlatform;
  struct NativeTestSelection
  {
    std::vector<std::size_t> selected;
    std::vector<std::size_t> excluded;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  // Pure eligibility from explicitly supplied execution-platform facts. This
  // neither selects a compiler nor establishes that a foreign runner works.
  [[nodiscard]] NativeTestSelection select_native_tests(
      std::span<const TestRegistration *const> registrations, const NativeSourcePlatform &platform);
  // Interpret only an already observed normal process exit. Signals, timeout,
  // incomplete evidence and launch failures must be checked by the executor.
  [[nodiscard]] bool native_test_exit_is_skipped(const TestRegistration &registration, int exitCode) noexcept;

  struct NativeTestDependencies
  {
    std::vector<std::vector<std::size_t>> dependencies;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  // Return preceding registration indexes for the existing Engine scheduler.
  // Serial registrations form barriers; independent registrations remain
  // parallel. Input pointers are borrowed only during this pure, reentrant
  // call. Results own their indexes. At most 65536 run registrations.
  [[nodiscard]] NativeTestDependencies make_native_test_dependencies(
      std::span<const TestRegistration *const> registrations);

  // Bind an already validated run registration to its produced executable,
  // or to its declared host command when no target is registered. Returns owned
  // literal argv: command prefix or runner/executable, then program arguments.
  // Does not resolve tools, read files, launch processes or print diagnostics.
  // The caller retains the registration's environment, timeout and exit policy.
  // Pure and safe for concurrent independent calls; no borrowed result storage.
  // Requires no unresolved artifact arguments; throws std::invalid_argument if
  // their bindings are missing. Use resolve_native_test_invocation for them.
  [[nodiscard]] std::vector<std::string> make_native_test_arguments(
      const TestRegistration &registration, const std::filesystem::path &executable);
  struct NativeTestInvocation
  {
    std::vector<std::string> arguments;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };

  // Bind already built artifacts without filesystem access or execution.
  // Positions address program arguments, excluding the command prefix or
  // runner/executable. Host commands require no executable argument.
  // Returned argv owns its data; maps/registrations can be released afterwards.
  // Pure, reentrant, and safe for concurrent calls on independent output values.
  [[nodiscard]] NativeTestInvocation resolve_native_test_invocation(
      const TestRegistration &registration, const std::filesystem::path &executable,
      const std::map<std::string, std::filesystem::path> &artifacts);
}
#endif
