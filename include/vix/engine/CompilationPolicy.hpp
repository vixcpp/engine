#ifndef VIX_ENGINE_COMPILATION_POLICY_HPP
#define VIX_ENGINE_COMPILATION_POLICY_HPP

#include <vix/engine/SanitizerMode.hpp>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine
{
  struct CompilationPolicy
  {
    std::vector<std::string> compileOptions;
    std::vector<std::string> linkOptions;
  };

  inline constexpr std::array<std::string_view, 6> gnu_default_warning_options{
      "-Wall", "-Wextra", "-Wno-unused-parameter", "-Woverloaded-virtual",
      "-Wformat-security", "-Wimplicit-fallthrough"};

  inline constexpr std::array<std::string_view, 2> msvc_default_warning_options{
      "/W4", "/wd4100"};

  enum class DefaultWarningMode { Enabled, Omitted };

  // Vix-owned GCC and Clang tasks use this policy. External build systems
  // retain their own profile and toolchain settings.
  inline CompilationPolicy resolve_gnu_compilation_policy(
      std::string_view profile, SanitizerMode sanitizer,
      DefaultWarningMode warnings = DefaultWarningMode::Enabled)
  {
    CompilationPolicy policy;
    const bool release = profile == "release";
    policy.compileOptions = release ? std::vector<std::string>{"-O3", "-DNDEBUG"}
                                    : std::vector<std::string>{"-O0", "-g"};
    if (warnings == DefaultWarningMode::Enabled)
      for (const auto option : gnu_default_warning_options)
        policy.compileOptions.emplace_back(option);

    if (sanitizer == SanitizerMode::None)
      return policy;

    if (!release && sanitizer == SanitizerMode::Thread)
      policy.compileOptions.front() = "-O1";
    if (release)
      policy.compileOptions.push_back("-g");

    policy.compileOptions.push_back("-fno-omit-frame-pointer");
    policy.compileOptions.push_back("-fno-optimize-sibling-calls");

    const char *instrumentation =
        sanitizer == SanitizerMode::Address ? "address"
        : sanitizer == SanitizerMode::Undefined ? "undefined"
        : sanitizer == SanitizerMode::Thread ? "thread"
                                            : "address,undefined";
    policy.compileOptions.push_back(std::string{"-fsanitize="} + instrumentation);
    policy.linkOptions.push_back(std::string{"-fsanitize="} + instrumentation);
    if (sanitizer == SanitizerMode::Undefined ||
        sanitizer == SanitizerMode::AddressUndefined)
      policy.compileOptions.push_back("-fno-sanitize-recover=all");
    return policy;
  }
}

#endif
