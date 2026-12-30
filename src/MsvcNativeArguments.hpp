#ifndef VIX_ENGINE_MSVC_NATIVE_ARGUMENTS_HPP
#define VIX_ENGINE_MSVC_NATIVE_ARGUMENTS_HPP
#include "NativeCompilerArguments.hpp"
#include "WindowsArguments.hpp"
#include <algorithm>

namespace vix::engine::native::detail
{
  inline NativeCompilerArguments resolve_msvc_native_compiler_arguments(
      const std::vector<std::string> &arguments, const std::filesystem::path &owner)
  {
    NativeCompilerArguments result;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
      const auto &argument = arguments[index];
      std::string flag = argument;
      if (!flag.empty() && flag.front() == '-') flag.front() = '/';
      const auto reject = [&] {
        result.issue = "unsupported or untracked MSVC compiler argument " + std::to_string(index + 1) +
            "; declare toolchain and file inputs explicitly; emission and output paths are controlled by Engine";
      };
      if (flag.empty() || flag.find('\0') != std::string::npos || flag.front() == '@') { reject(); return result; }
      const auto scalar = [&](std::string_view name) -> std::optional<std::string> {
        if (!flag.starts_with(name)) return std::nullopt;
        if (flag.size() > name.size()) return argument.substr(name.size());
        if (index + 1 == arguments.size() || arguments[index + 1].empty() || arguments[index + 1].front() == '@' ||
            arguments[index + 1].find('\0') != std::string::npos) return std::string{};
        return arguments[++index];
      };
      if (const auto path = scalar("/I"))
      {
        if (path->empty()) { reject(); return result; }
        const std::filesystem::path selected{std::u8string{path->begin(), path->end()}};
#ifdef _WIN32
        if (selected.has_root_name() && !selected.is_absolute()) { reject(); return result; }
#endif
        const auto absolute = selected.is_absolute() ? selected : owner / selected;
        const auto bytes = absolute.u8string();
        result.arguments.push_back("/I" + std::string{bytes.begin(), bytes.end()}); result.includeDirectories.push_back(absolute);
      }
      else if (const auto definition = scalar("/D"))
      {
        if (definition->empty() || std::string_view{*definition}.substr(0, definition->find('=')).find_first_of("\r\n") != std::string_view::npos)
        { reject(); return result; }
        result.arguments.push_back("/D" + *definition); result.definitions.push_back(*definition);
        if (native_macro_identifier(*definition) == "NDEBUG") result.requirements.assertions = false;
      }
      else if (const auto undefined = scalar("/U"))
      {
        if (undefined->empty() || undefined->find_first_of("\r\n") != std::string::npos) { reject(); return result; }
        result.arguments.push_back("/U" + *undefined);
        if (native_macro_identifier(*undefined) == "NDEBUG") result.requirements.assertions = true;
      }
      else
      {
        const bool warning = flag == "/W0" || flag == "/W1" || flag == "/W2" || flag == "/W3" || flag == "/W4" ||
            flag == "/Wall" || flag == "/WX" || flag == "/WX-" ||
            ((flag.starts_with("/wd") || flag.starts_with("/we")) && flag.size() > 3 &&
             std::all_of(flag.begin() + 3, flag.end(), [](char value) { return value >= '0' && value <= '9'; }));
        const bool optimization = flag == "/O1" || flag == "/O2" || flag == "/Od" || flag == "/Ob0" || flag == "/Ob1" ||
            flag == "/Ob2" || flag == "/Ob3" || flag == "/Oi" || flag == "/Oi-" || flag == "/Os" || flag == "/Ot";
        const bool supported = warning || optimization || flag == "/Z7" || flag == "/MD" || flag == "/MDd" ||
            flag == "/MT" || flag == "/MTd" || flag == "/EHsc" || flag == "/EHs-c-" || flag == "/GR" || flag == "/GR-" ||
            flag == "/fp:precise" || flag == "/fp:strict" || flag == "/fp:fast" || flag == "/utf-8" || flag == "/Zl" ||
            flag == "/permissive-" || flag == "/Zc:__cplusplus" || flag == "/fsanitize=address";
        if (!supported) { reject(); return result; }
        result.arguments.push_back(argument);
        if (flag == "/MD") result.requirements.msvcRuntime = NativeMsvcRuntime::dynamic;
        else if (flag == "/MDd") result.requirements.msvcRuntime = NativeMsvcRuntime::dynamic_debug;
        else if (flag == "/MT") result.requirements.msvcRuntime = NativeMsvcRuntime::static_;
        else if (flag == "/MTd") result.requirements.msvcRuntime = NativeMsvcRuntime::static_debug;
        else if (flag == "/EHsc") result.requirements.exceptions = true;
        else if (flag == "/EHs-c-") result.requirements.exceptions = false;
        else if (flag == "/GR") result.requirements.rtti = true;
        else if (flag == "/GR-") result.requirements.rtti = false;
      }
    }
    return result;
  }

  inline NativeCompilerArguments resolve_msvc_environment_arguments(std::string_view value, const std::filesystem::path &owner)
  {
    auto parsed = vix::engine::detail::parse_windows_arguments(value, 1024, 1024);
    if (!parsed)
    { NativeCompilerArguments result; result.issue = "MSVC environment arguments require balanced Windows quoting, valid UTF-8 and at most 1024 UTF-16 units"; return result; }
    // CL and _CL_ interpret the first '#' in each token as '='. This is an
    // environment-only rule; explicit compiler arguments keep their bytes.
    for (auto &argument : *parsed)
      if (const auto position = argument.find('#'); position != argument.npos) argument[position] = '=';
    return resolve_msvc_native_compiler_arguments(*parsed, owner);
  }
}
#endif
