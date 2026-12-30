#ifndef VIX_ENGINE_NATIVE_COMPILER_ARGUMENTS_HPP
#define VIX_ENGINE_NATIVE_COMPILER_ARGUMENTS_HPP
#include "NativeCompileRequirements.hpp"
#include "NativeMacroDefinition.hpp"
#include <filesystem>

namespace vix::engine::native::detail
{
  struct NativeCompilerArguments
  {
    std::vector<std::string> arguments;
    std::vector<std::filesystem::path> includeDirectories;
    std::vector<std::string> definitions;
    NativeCompileOptions requirements;
    std::string issue;
  };
  // One semantic boundary for already selected command dialects. Each backend
  // retains its own option grammar and source-owner-relative path policy.
  [[nodiscard]] NativeCompilerArguments resolve_native_compiler_arguments(
      const std::vector<std::string> &arguments, const std::filesystem::path &owner, std::string_view compilerFamily);
  // Driver controls, opaque inputs and output paths remain Engine-owned.
  // Search paths are made explicit relative to the selected source owner and
  // become normal include-namespace and compiler dependency observations.
  inline NativeCompilerArguments resolve_gnu_native_compiler_arguments(
      const std::vector<std::string> &arguments, const std::filesystem::path &owner)
  {
    NativeCompilerArguments result;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
      const auto &argument = arguments[index];
      const std::string_view value{argument};
      const auto reject = [&] {
        result.issue = "unsupported or untracked native compiler argument " + std::to_string(index + 1) +
            "; declare language, toolchain and file inputs explicitly; emission and output paths are controlled by Engine";
      };
      if (value.empty() || value.find('\0') != value.npos || value.front() == '@') { reject(); return result; }
      const auto scalar = [&](std::string_view name) -> std::optional<std::string> {
        if (!value.starts_with(name)) return std::nullopt;
        if (value.size() > name.size()) return std::string{value.substr(name.size())};
        if (index + 1 == arguments.size() || arguments[index + 1].empty() || arguments[index + 1].front() == '@')
          return std::string{};
        return arguments[++index];
      };
      if (const auto path = scalar("-I"))
      {
        if (path->empty()) { reject(); return result; }
        std::u8string bytes;
        for (const char byte : *path) bytes.push_back(static_cast<char8_t>(static_cast<unsigned char>(byte)));
        const std::filesystem::path selected{bytes};
        // Do not collapse a symlink followed by '..': the compiler observes
        // the selected locator, not its lexical approximation.
        const auto absolute = selected.is_absolute() ? selected : owner / selected;
        const auto encoded = absolute.u8string();
        result.arguments.insert(result.arguments.end(), {"-I", std::string{encoded.begin(), encoded.end()}});
        result.includeDirectories.push_back(absolute);
      }
      else if (const auto definition = scalar("-D"))
      {
        if (definition->empty()) { reject(); return result; }
        // GCC and Clang differ on command-line macro-name line splices.
        // A portable reserved-identity check cannot guess their interpretation.
        if (std::string_view{*definition}.substr(0, definition->find('=')).find_first_of("\r\n") != std::string::npos)
        { reject(); return result; }
        result.arguments.push_back("-D" + *definition); result.definitions.push_back(*definition);
        if (native_macro_identifier(*definition) == "NDEBUG") result.requirements.assertions = false;
      }
      else if (const auto undefined = scalar("-U"))
      {
        if (undefined->empty() || undefined->find_first_of("\r\n") != std::string::npos ||
            native_macro_identifier(*undefined) == "_GLIBCXX_USE_CXX11_ABI") { reject(); return result; }
        result.arguments.push_back("-U" + *undefined);
        if (native_macro_identifier(*undefined) == "NDEBUG") result.requirements.assertions = true;
      }
      else
      {
        const bool optimization = value == "-O0" || value == "-O1" || value == "-O2" || value == "-O3" ||
            value == "-Os" || value == "-Oz" || value == "-Og" || value == "-Ofast";
        const bool debug = value == "-g" || value == "-g0" || value == "-g1" || value == "-g2" || value == "-g3" ||
            value == "-gdwarf-2" || value == "-gdwarf-3" || value == "-gdwarf-4" || value == "-gdwarf-5";
        if (!optimization && !debug && value != "-w" && untracked_compile_option({argument}))
        { reject(); return result; }
        result.arguments.push_back(argument);
        if (value == "-fexceptions") result.requirements.exceptions = true;
        else if (value == "-fno-exceptions") result.requirements.exceptions = false;
        else if (value == "-frtti") result.requirements.rtti = true;
        else if (value == "-fno-rtti") result.requirements.rtti = false;
        else if (value == "-fPIC" || value == "-fpic") result.requirements.pic = true;
        else if (value == "-fno-PIC" || value == "-fno-pic") result.requirements.pic = false;
      }
    }
    return result;
  }
}
#endif
