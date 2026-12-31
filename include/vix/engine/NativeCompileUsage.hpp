#ifndef VIX_ENGINE_NATIVE_COMPILE_USAGE_HPP
#define VIX_ENGINE_NATIVE_COMPILE_USAGE_HPP
#include <vix/engine/NativeProject.hpp>
#include <string_view>

namespace vix::engine::native
{
  struct NativeCompileUsageArguments
  {
    // Position-dependent options precede include/SDK arguments. Remaining
    // explicit constraints follow SDK options and precede caller overrides.
    std::vector<std::string> earlyArguments;
    std::vector<std::string> arguments;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };

  // Pure conversion of explicit scalar requirements using the native command
  // dialect. Does not choose a profile, standard, sanitizer, tool, source or
  // file destination, and performs no I/O. Frontends must still establish the
  // selected toolchain's capabilities and preserve requirements' visibility.
  [[nodiscard]] NativeCompileUsageArguments native_compile_usage_arguments(
      const NativeCompileOptions &options, NativeLanguage language, std::string_view compilerFamily);
}
#endif
