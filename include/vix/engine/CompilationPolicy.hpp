#ifndef VIX_ENGINE_COMPILATION_POLICY_HPP
#define VIX_ENGINE_COMPILATION_POLICY_HPP

#include <vix/engine/SanitizerMode.hpp>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine
{
  enum class SanitizerOptionIssue { empty, unsupported, conflict, invalid_mode };

  [[nodiscard]] inline std::optional<SanitizerOptionIssue> validate_gnu_sanitizer_options(
      SanitizerMode mode, const std::vector<std::string> &options)
  {
    if (mode != SanitizerMode::None && mode != SanitizerMode::Address &&
        mode != SanitizerMode::Undefined && mode != SanitizerMode::Thread &&
        mode != SanitizerMode::AddressUndefined) return SanitizerOptionIssue::invalid_mode;
    const bool address = mode == SanitizerMode::Address || mode == SanitizerMode::AddressUndefined;
    const bool undefined = mode == SanitizerMode::Undefined || mode == SanitizerMode::AddressUndefined;
    const bool thread = mode == SanitizerMode::Thread;
    for (const auto &option : options)
    {
      const bool enable = option.rfind("-fsanitize=", 0) == 0;
      const bool disable = option.rfind("-fno-sanitize=", 0) == 0;
      if (!enable && !disable) continue;
      std::string_view names{option};
      names.remove_prefix(enable ? sizeof("-fsanitize=") - 1 : sizeof("-fno-sanitize=") - 1);
      if (names.empty()) return SanitizerOptionIssue::empty;
      while (!names.empty())
      {
        const auto comma = names.find(',');
        const auto name = names.substr(0, comma);
        const bool selected = name == "address" ? address : name == "undefined" ? undefined
            : name == "thread" ? thread : false;
        if (name != "address" && name != "undefined" && name != "thread")
          return SanitizerOptionIssue::unsupported;
        if ((enable && !selected) || (disable && selected)) return SanitizerOptionIssue::conflict;
        if (comma == std::string_view::npos) break;
        names.remove_prefix(comma + 1);
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] inline std::string_view sanitizer_option_issue_message(SanitizerOptionIssue issue) noexcept
  {
    switch (issue)
    {
    case SanitizerOptionIssue::empty: return "raw sanitizer option is empty";
    case SanitizerOptionIssue::unsupported: return "raw sanitizer option is not supported by the diagnostic policy";
    case SanitizerOptionIssue::conflict: return "raw sanitizer option conflicts with the effective diagnostic mode";
    case SanitizerOptionIssue::invalid_mode: return "unsupported diagnostic mode";
    }
    return "unsupported diagnostic mode";
  }

  // Native MSVC accepts AddressSanitizer instrumentation only. This is option
  // consistency, not evidence that the selected compiler/SDK provides a runtime.
  [[nodiscard]] inline std::optional<SanitizerOptionIssue> validate_msvc_sanitizer_options(
      SanitizerMode mode, const std::vector<std::string> &options)
  {
    if (mode != SanitizerMode::None && mode != SanitizerMode::Address) return SanitizerOptionIssue::invalid_mode;
    for (const auto &option : options)
    {
      const std::string_view value{option};
      std::string linkControl{value};
      for (auto &character : linkControl) if (character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
      if (linkControl.starts_with('-')) linkControl.front() = '/';
      if (linkControl == "/INFERASANLIBS" || linkControl == "/INFERASANLIBS:NO")
      {
        if ((linkControl == "/INFERASANLIBS") != (mode == SanitizerMode::Address)) return SanitizerOptionIssue::conflict;
        continue;
      }
      if (!value.starts_with("/fsanitize=") && !value.starts_with("-fsanitize=")) continue;
      const auto names = value.substr(11);
      if (names.empty()) return SanitizerOptionIssue::empty;
      if (names != "address") return SanitizerOptionIssue::unsupported;
      if (mode != SanitizerMode::Address) return SanitizerOptionIssue::conflict;
    }
    return std::nullopt;
  }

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

  inline constexpr std::array<std::string_view, 8> gnu_strict_warning_options{
      "-Wconversion", "-Wsign-conversion", "-Wfloat-conversion", "-Wshadow",
      "-Wunused-parameter", "-Wnon-virtual-dtor", "-Wpedantic", "-Wformat=2"};

  enum class DefaultWarningMode { Enabled, Omitted };
  enum class CompilationLanguage { Cxx, C };

  // Vix-owned GCC and Clang tasks use this policy. External build systems
  // retain their own profile and toolchain settings.
  inline CompilationPolicy resolve_gnu_compilation_policy(
      std::string_view profile, SanitizerMode sanitizer,
      DefaultWarningMode warnings = DefaultWarningMode::Enabled,
      CompilationLanguage language = CompilationLanguage::Cxx)
  {
    CompilationPolicy policy;
    const bool release = profile == "release";
    policy.compileOptions = release ? std::vector<std::string>{"-O3", "-DNDEBUG"}
                                    : std::vector<std::string>{"-O0", "-g"};
    if (warnings == DefaultWarningMode::Enabled)
      for (const auto option : gnu_default_warning_options)
        if (language != CompilationLanguage::C || option != "-Woverloaded-virtual")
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

  // This is argument policy, not proof that a selected compiler/SDK provides
  // the requested runtime. Backend admission must establish those facts too.
  inline std::optional<CompilationPolicy> resolve_msvc_compilation_policy(
      std::string_view profile, SanitizerMode sanitizer,
      DefaultWarningMode warnings = DefaultWarningMode::Enabled,
      CompilationLanguage language = CompilationLanguage::Cxx, bool staticRuntime = false)
  {
    if ((profile != "debug" && profile != "development" && profile != "release") ||
        (sanitizer != SanitizerMode::None && sanitizer != SanitizerMode::Address) ||
        (warnings != DefaultWarningMode::Enabled && warnings != DefaultWarningMode::Omitted) ||
        (language != CompilationLanguage::C && language != CompilationLanguage::Cxx)) return std::nullopt;
    CompilationPolicy policy;
    const bool release = profile == "release";
    policy.compileOptions = release ? std::vector<std::string>{"/O2", "/DNDEBUG"} : std::vector<std::string>{"/Od", "/Z7"};
    policy.compileOptions.push_back(staticRuntime ? release ? "/MT" : "/MTd" : release ? "/MD" : "/MDd");
    if (warnings == DefaultWarningMode::Enabled)
      for (const auto option : msvc_default_warning_options) policy.compileOptions.emplace_back(option);
    if (language == CompilationLanguage::Cxx)
      policy.compileOptions.insert(policy.compileOptions.end(), {"/EHsc", "/GR"});
    if (!release) policy.linkOptions.insert(policy.linkOptions.end(), {"/DEBUG:FULL", "/INCREMENTAL:NO"});
    if (sanitizer == SanitizerMode::Address)
    {
      policy.compileOptions.push_back("/fsanitize=address");
      if (release) policy.compileOptions.push_back("/Z7");
      policy.linkOptions.insert(policy.linkOptions.end(), {"/INFERASANLIBS", "/INCREMENTAL:NO"});
    }
    return policy;
  }

  // Dispatch only after identifying the actual command dialect. SDK/runtime
  // capability admission remains the responsibility of toolchain observation.
  [[nodiscard]] inline std::optional<CompilationPolicy> resolve_native_compilation_policy(
      std::string_view compilerFamily, std::string_view profile, SanitizerMode sanitizer,
      DefaultWarningMode warnings = DefaultWarningMode::Enabled,
      CompilationLanguage language = CompilationLanguage::Cxx)
  {
    if (compilerFamily == "msvc") return resolve_msvc_compilation_policy(profile, sanitizer, warnings, language);
    if (compilerFamily != "gcc" && compilerFamily != "clang" && compilerFamily != "apple-clang") return std::nullopt;
    if ((profile != "debug" && profile != "development" && profile != "release") ||
        (warnings != DefaultWarningMode::Enabled && warnings != DefaultWarningMode::Omitted) ||
        (language != CompilationLanguage::C && language != CompilationLanguage::Cxx) ||
        validate_gnu_sanitizer_options(sanitizer, {})) return std::nullopt;
    return resolve_gnu_compilation_policy(profile, sanitizer, warnings, language);
  }
}

#endif
