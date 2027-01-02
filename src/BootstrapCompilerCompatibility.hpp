#ifndef VIX_ENGINE_BOOTSTRAP_COMPILER_COMPATIBILITY_HPP
#define VIX_ENGINE_BOOTSTRAP_COMPILER_COMPATIBILITY_HPP

#include <vix/engine/ContentHash.hpp>
#include "NativeMacroDefinition.hpp"
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace vix::engine::bootstrap::compiler_compatibility
{
  // Recipe compatibility is not a compiler cache identity. Keep the complete
  // macro set and compiler majors, but allow vendor branding/minor releases to
  // vary. Typed native-input probes separately validate family, target, data
  // layout and standard-library ABI. The resolved plan still binds the actual
  // local executable/resources/runtime bytes and the full observed identities.
  inline std::optional<std::string> macro_identity(std::string_view evidence)
  {
    if (evidence.empty() || evidence.size() > 1024 * 1024) return std::nullopt;
    std::map<std::string, std::string> definitions;
    std::string *continuation = nullptr;
    while (!evidence.empty())
    {
      const auto end = evidence.find('\n');
      auto line = evidence.substr(0, end);
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      evidence = end == evidence.npos ? std::string_view{} : evidence.substr(end + 1);
      if (line.size() > 65536 || line.find('\0') != line.npos) return std::nullopt;
      if (continuation)
      {
        continuation->append("\n");
        continuation->append(line);
        if (line.empty() || line.back() != '\\') continuation = nullptr;
        continue;
      }
      if (line.empty()) continue;
      if (!line.starts_with("#define ")) return std::nullopt;
      const auto definition = line.substr(8);
      const auto identifier = native::detail::native_macro_identifier(definition);
      if (!identifier || definitions.size() >= 16384) return std::nullopt;
      const auto name = *identifier;
      const bool release = name == "__VERSION__" || name == "__GNUC_MINOR__" ||
          name == "__GNUC_PATCHLEVEL__" || name == "__clang_minor__" ||
          name == "__clang_patchlevel__" || name == "__clang_version__" ||
          name == "__apple_build_version__";
      // Presence remains significant even for local release information.
      const auto [item, inserted] = definitions.emplace(std::string{name},
          release ? "<local-release>" : std::string{definition});
      if (!inserted || (release && !line.empty() && line.back() == '\\')) return std::nullopt;
      if (!line.empty() && line.back() == '\\') continuation = &item->second;
    }
    if (continuation || !definitions.contains("__GNUC__")) return std::nullopt;
    std::string identity{"bootstrap-compiler-macros-v1\n"};
    for (const auto &[name, definition] : definitions)
      identity += std::to_string(name.size()) + ':' + name +
                  std::to_string(definition.size()) + ':' + definition;
    return sha256_hex(identity);
  }
}
#endif
