#ifndef VIX_ENGINE_NATIVE_COMPILE_REQUIREMENTS_HPP
#define VIX_ENGINE_NATIVE_COMPILE_REQUIREMENTS_HPP

#include <vix/engine/NativeProject.hpp>
#include <optional>
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  inline bool valid_native_warning_options(const std::vector<std::string> &values, bool msvc)
  {
    if (values.size() > 64) return false;
    for (std::size_t index = 0; index < values.size(); ++index)
    {
      const std::string_view value = values[index];
      if (std::find(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(index), value) !=
          values.begin() + static_cast<std::ptrdiff_t>(index)) return false;
      if (msvc)
      {
        if (value == "/Wall") continue;
        if (value.size() != 7 || !value.starts_with("/w") ||
            ((value[2] < '1' || value[2] > '4') && value[2] != 'e') ||
            !std::all_of(value.begin() + 3, value.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
      }
      else if (value.size() <= 2 || value.size() > 128 || !value.starts_with("-W") ||
          value.starts_with("-Wno-") || value == "-Wno" || value.starts_with("-Werror") || value == "-Wfatal-errors" ||
          !std::all_of(value.begin() + 2, value.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '=';
          })) return false;
    }
    return true;
  }

  inline void append_native_warning_options(const NativeCompileOptions &from, NativeCompileOptions &into)
  {
    const auto append = [](const auto &source, auto &destination) {
      for (const auto &value : source)
        if (std::find(destination.begin(), destination.end(), value) == destination.end()) destination.push_back(value);
    };
    append(from.gnuWarningOptions, into.gnuWarningOptions);
    append(from.msvcWarningOptions, into.msvcWarningOptions);
  }
  template <typename T>
  bool merge_compile_value(const std::optional<T> &from, std::optional<T> &into)
  {
    if (!from) return true;
    if (into && into != from) return false;
    into = from;
    return true;
  }

  // Requirements are constraints, not an order-dependent list of flags.
  inline std::optional<std::string_view> merge_compile_options(
      const NativeCompileOptions &from, NativeCompileOptions &into, bool cxx, bool policies = true)
  {
    if (cxx && !merge_compile_value(from.exceptions, into.exceptions)) return "exceptions";
    if (cxx && !merge_compile_value(from.rtti, into.rtti)) return "rtti";
    if (!merge_compile_value(from.pic, into.pic)) return "pic";
    if (!merge_compile_value(from.assertions, into.assertions)) return "assertions";
    if (!merge_compile_value(from.msvcRuntime, into.msvcRuntime)) return "msvc-runtime";
    if (policies && !merge_compile_value(from.warnings, into.warnings)) return "warnings";
    if (policies && !merge_compile_value(from.warningsAsErrors, into.warningsAsErrors)) return "warnings-as-errors";
    if (policies) append_native_warning_options(from, into);
    return std::nullopt;
  }

  inline void inherit_compile_policy(const NativeCompileOptions &from, NativeCompileOptions &into)
  {
    const auto rank = [](NativeWarningMode mode) {
      return mode == NativeWarningMode::strict ? 2 : mode == NativeWarningMode::default_ ? 1 : 0;
    };
    if (from.warnings && (!into.warnings || rank(*from.warnings) > rank(*into.warnings))) into.warnings = from.warnings;
    if (from.warningsAsErrors) into.warningsAsErrors = into.warningsAsErrors.value_or(false) || *from.warningsAsErrors;
    append_native_warning_options(from, into);
  }

  inline void override_compile_policy(const NativeCompileOptions &from, NativeCompileOptions &into)
  {
    if (from.warnings) into.warnings = from.warnings;
    if (from.warningsAsErrors) into.warningsAsErrors = from.warningsAsErrors;
    append_native_warning_options(from, into);
  }

  inline std::optional<std::size_t> untracked_compile_option(const std::vector<std::string> &options)
  {
    for (std::size_t index = 0; index < options.size(); ++index)
    {
      const std::string_view option = options[index];
      if (option == "-fexceptions" || option == "-fno-exceptions" || option == "-frtti" || option == "-fno-rtti" ||
          option == "-fPIC" || option == "-fpic" || option == "-fno-PIC" || option == "-fno-pic" ||
          option == "-pthread" || option == "-fno-omit-frame-pointer" || option == "-fno-optimize-sibling-calls" ||
          option == "-fno-strict-aliasing" || option == "-fstrict-aliasing" || option == "-fwrapv" || option == "-fno-wrapv" ||
          option == "-fno-common" || option == "-fcommon" || option == "-fno-sanitize-recover=all" ||
          option == "-fvisibility=default" || option == "-fvisibility=hidden" || option == "-fvisibility=internal" ||
          option == "-fvisibility=protected" || option == "-fvisibility-inlines-hidden" || option == "-fno-visibility-inlines-hidden") continue;
      // Warning names are scalar data. Comma forwarding (-Wp/-Wa/-Wl),
      // response files, file/search options and driver escapes are excluded.
      if (option.starts_with("-W") && option.size() > 2 && std::all_of(option.begin() + 2, option.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '=';
          })) continue;
      if (option.starts_with("-fsanitize=") || option.starts_with("-fno-sanitize=")) continue; // Mode checked by CompilationPolicy.
      return index;
    }
    return std::nullopt;
  }
}
#endif
