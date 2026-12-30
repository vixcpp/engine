#ifndef VIX_ENGINE_MSVC_NATIVE_ENVIRONMENT_HPP
#define VIX_ENGINE_MSVC_NATIVE_ENVIRONMENT_HPP
#include "MsvcNativeArguments.hpp"
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/CompilationPolicy.hpp>
#include <set>

namespace vix::engine::native::detail
{
  struct MsvcCompilerEnvironment
  {
    // CL is prepended to the compiler command; _CL_ is appended. INCLUDE is
    // searched after explicit /I arguments. These are lookup roots, not new
    // compiler arguments: the native environment retains execution authority.
    std::vector<std::filesystem::path> prependIncludes, appendIncludes, systemIncludes;
    std::vector<std::string> prependArguments, appendArguments;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  // Resolve only configured roots, without walking an SDK or running a tool.
  // One additional root is reserved for the translation unit's source folder.
  inline MsvcCompilerEnvironment resolve_msvc_compiler_environment(const std::filesystem::path &owner,
      const NativeToolchainEnvironment *environment, bool requireIncludes = false)
  {
    namespace fs = std::filesystem;
    MsvcCompilerEnvironment result;
    if (!owner.is_absolute() || owner.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
    { result.issue = "MSVC environment requires an absolute project owner without NUL"; return result; }
    if (environment && !environment->issue().empty()) { result.issue = environment->issue(); return result; }
    std::set<fs::path> unique;
    const auto append = [&](std::vector<fs::path> &roots, fs::path path) {
      if (path.has_root_name() && !path.is_absolute()) return false;
      path = normalize_dependency_path(path.is_absolute() ? path : owner / path);
      if (!path.has_filename() && path != path.root_path()) path = path.parent_path();
      if (!path.is_absolute() || path.native().size() > 4096 || path.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
      unique.insert(path); if (unique.size() > 63) return false;
      if (std::find(roots.begin(), roots.end(), path) == roots.end()) roots.push_back(std::move(path));
      return true;
    };
    for (const auto *name : {"CL", "_CL_"})
      if (const auto value = native_environment_value(environment, name); value && !value->empty())
      {
        auto parsed = resolve_msvc_environment_arguments(*value, owner);
        if (!parsed.issue.empty()) { result.issue = std::string{name} + ": " + parsed.issue; return result; }
        auto &roots = std::string_view{name} == "CL" ? result.prependIncludes : result.appendIncludes;
        for (const auto &path : parsed.includeDirectories)
          if (!append(roots, path)) { result.issue = std::string{name} + ": MSVC include roots exceed their limit or have an ambiguous path"; return result; }
        (std::string_view{name} == "CL" ? result.prependArguments : result.appendArguments) = std::move(parsed.arguments);
      }
    const auto include = native_environment_value(environment, "INCLUDE");
    if (requireIncludes && result.prependIncludes.empty() && result.appendIncludes.empty() && (!include || include->empty()))
    { result.issue = "MSVC standard-library observation requires configured INCLUDE roots from a compatible developer environment"; return result; }
    if (include)
    {
      if (include->size() > 65536 || include->find('\0') != include->npos)
      { result.issue = "MSVC INCLUDE exceeds its observation limit or contains NUL"; return result; }
      for (std::size_t offset = 0; offset <= include->size();)
      {
        const auto end = include->find(';', offset);
        auto part = std::string_view{*include}.substr(offset, end == include->npos ? include->size() - offset : end - offset);
        if (part.starts_with('"') && part.ends_with('"') && part.size() >= 2) { part.remove_prefix(1); part.remove_suffix(1); }
        if (part.find('"') != part.npos || part.size() > 4096)
        { result.issue = "MSVC INCLUDE contains an unsupported or excessive search root"; return result; }
        if (!append(result.systemIncludes, fs::path{std::u8string{part.begin(), part.end()}}))
        { result.issue = "MSVC INCLUDE exceeds its search-root limit or has an ambiguous path"; return result; }
        if (end == include->npos) break;
        offset = end + 1;
      }
    }
    return result;
  }
  inline std::string msvc_environment_sanitizer_issue(const MsvcCompilerEnvironment &environment, SanitizerMode mode)
  {
    if (!environment.valid()) return environment.issue;
    if (const auto issue = validate_msvc_sanitizer_options(mode, {})) return std::string{sanitizer_option_issue_message(*issue)};
    if (const auto issue = validate_msvc_sanitizer_options(mode, environment.prependArguments))
      return "CL: " + std::string{sanitizer_option_issue_message(*issue)};
    if (const auto issue = validate_msvc_sanitizer_options(mode, environment.appendArguments))
      return "_CL_: " + std::string{sanitizer_option_issue_message(*issue)};
    return {};
  }
}
#endif
