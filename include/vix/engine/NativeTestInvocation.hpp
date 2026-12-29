#ifndef VIX_ENGINE_NATIVE_TEST_INVOCATION_HPP
#define VIX_ENGINE_NATIVE_TEST_INVOCATION_HPP

#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace vix::engine::native
{
  // Bind an already validated run registration to its produced executable.
  // Returns owned literal argv: runner prefix, executable, program arguments.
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
  // Positions address program arguments, excluding runner and executable.
  // Returned argv owns its data; maps/registrations can be released afterwards.
  // Pure, reentrant, and safe for concurrent calls on independent output values.
  [[nodiscard]] NativeTestInvocation resolve_native_test_invocation(
      const TestRegistration &registration, const std::filesystem::path &executable,
      const std::map<std::string, std::filesystem::path> &artifacts);
}
#endif
