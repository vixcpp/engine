#ifndef VIX_ENGINE_NATIVE_TEST_INVOCATION_HPP
#define VIX_ENGINE_NATIVE_TEST_INVOCATION_HPP

#include <vix/engine/NativeProject.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace vix::engine::native
{
  // Bind an already validated run registration to its produced executable.
  // Returns owned literal argv: runner prefix, executable, program arguments.
  // Does not resolve tools, read files, launch processes or print diagnostics.
  // The caller retains the registration's environment, timeout and exit policy.
  // Pure and safe for concurrent independent calls; no borrowed result storage.
  [[nodiscard]] std::vector<std::string> make_native_test_arguments(
      const TestRegistration &registration, const std::filesystem::path &executable);
}
#endif
