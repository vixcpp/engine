#ifndef VIX_ENGINE_MSVC_NATIVE_ENVIRONMENT_HPP
#define VIX_ENGINE_MSVC_NATIVE_ENVIRONMENT_HPP
#include "MsvcNativeArguments.hpp"
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/CompilationPolicy.hpp>
#include <vix/engine/NativeLinkOptions.hpp>
#include "WindowsArguments.hpp"
#include <set>

namespace vix::engine::native::detail
{
  inline bool append_msvc_environment_root(const std::filesystem::path &owner, std::filesystem::path path,
      std::vector<std::filesystem::path> &roots, std::set<std::filesystem::path> &unique)
  {
    namespace fs = std::filesystem;
    if (path.has_root_name() && !path.is_absolute()) return false;
    path = normalize_dependency_path(path.is_absolute() ? path : owner / path);
    if (!path.has_filename() && path != path.root_path()) path = path.parent_path();
    if (!path.is_absolute() || path.native().size() > 4096 || path.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
    unique.insert(path); if (unique.size() > 63) return false;
    if (std::find(roots.begin(), roots.end(), path) == roots.end()) roots.push_back(std::move(path));
    return true;
  }
  inline std::string append_msvc_environment_search_list(std::string_view value, std::string_view variable,
      const std::filesystem::path &owner, std::vector<std::filesystem::path> &roots, std::set<std::filesystem::path> &unique)
  {
    if (value.size() > 65536 || value.find('\0') != value.npos)
      return "MSVC " + std::string{variable} + " exceeds its observation limit or contains NUL";
    for (std::size_t offset = 0; offset <= value.size();)
    {
      const auto end = value.find(';', offset);
      auto part = value.substr(offset, end == value.npos ? value.size() - offset : end - offset);
      if (part.starts_with('"') && part.ends_with('"') && part.size() >= 2) { part.remove_prefix(1); part.remove_suffix(1); }
      if (part.find('"') != part.npos || part.size() > 4096)
        return "MSVC " + std::string{variable} + " contains an unsupported or excessive search root";
      if (!append_msvc_environment_root(owner, std::filesystem::path{std::u8string{part.begin(), part.end()}}, roots, unique))
        return "MSVC " + std::string{variable} + " exceeds its search-root limit or has an ambiguous path";
      if (end == value.npos) break;
      offset = end + 1;
    }
    return {};
  }
  struct MsvcCompilerEnvironment
  {
    // CL is prepended to the compiler command; _CL_ is appended. INCLUDE is
    // searched after explicit /I arguments. These are lookup roots, not new
    // compiler arguments: the native environment retains execution authority.
    std::vector<std::filesystem::path> prependIncludes, appendIncludes, systemIncludes;
    std::vector<std::string> prependArguments, appendArguments;
    NativeCompileOptions appendRequirements{};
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
      return append_msvc_environment_root(owner, std::move(path), roots, unique);
    };
    for (const auto *name : {"CL", "_CL_"})
      if (const auto value = native_environment_value(environment, name); value && !value->empty())
      {
        auto parsed = resolve_msvc_environment_arguments(*value, owner);
        if (!parsed.issue.empty()) { result.issue = std::string{name} + ": " + parsed.issue; return result; }
        auto &roots = std::string_view{name} == "CL" ? result.prependIncludes : result.appendIncludes;
        for (const auto &path : parsed.includeDirectories)
          if (!append(roots, path)) { result.issue = std::string{name} + ": MSVC include roots exceed their limit or have an ambiguous path"; return result; }
        if (std::string_view{name} == "_CL_") result.appendRequirements = parsed.requirements;
        (std::string_view{name} == "CL" ? result.prependArguments : result.appendArguments) = std::move(parsed.arguments);
      }
    const auto include = native_environment_value(environment, "INCLUDE");
    if (requireIncludes && result.prependIncludes.empty() && result.appendIncludes.empty() && (!include || include->empty()))
    { result.issue = "MSVC standard-library observation requires configured INCLUDE roots from a compatible developer environment"; return result; }
    if (include)
      result.issue = append_msvc_environment_search_list(*include, "INCLUDE", owner, result.systemIncludes, unique);
    return result;
  }
  struct MsvcLinkEnvironment
  {
    // LINK searches its current directory before configured LIB roots. Keep
    // logical paths: symlink/.. lookup and namespace binding are observed later.
    std::vector<std::filesystem::path> libraryDirectories;
    std::vector<std::string> prependArguments, appendArguments;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  inline MsvcLinkEnvironment resolve_msvc_link_environment(const std::filesystem::path &owner,
      const NativeToolchainEnvironment *environment)
  {
    namespace fs = std::filesystem;
    MsvcLinkEnvironment result;
    if (!owner.is_absolute() || owner.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
    { result.issue = "MSVC link environment requires an absolute project owner without NUL"; return result; }
    if (environment && !environment->issue().empty()) { result.issue = environment->issue(); return result; }
    std::set<fs::path> unique;
    if (!append_msvc_environment_root(owner, owner, result.libraryDirectories, unique))
    { result.issue = "invalid MSVC linker working directory"; return result; }
    if (const auto libraries = native_environment_value(environment, "LIB"))
    {
      result.issue = append_msvc_environment_search_list(*libraries, "LIB", owner, result.libraryDirectories, unique);
      if (!result.valid()) return result;
    }
    for (const auto *name : {"LINK", "_LINK_"})
      if (const auto value = native_environment_value(environment, name); value && !value->empty())
      {
        auto parsed = vix::engine::detail::parse_windows_arguments(*value, 32767, 4096);
        if (!parsed) { result.issue = std::string{name} + ": malformed or excessive MSVC linker environment arguments"; return result; }
        if (const auto issue = validate_msvc_native_link_options(*parsed))
        { result.issue = std::string{name} + ": " + issue->message; return result; }
        (std::string_view{name} == "LINK" ? result.prependArguments : result.appendArguments) = std::move(*parsed);
      }
    return result;
  }
  inline std::string msvc_link_environment_sanitizer_issue(const MsvcLinkEnvironment &environment, SanitizerMode mode)
  {
    if (!environment.valid()) return environment.issue;
    if (const auto issue = validate_msvc_sanitizer_options(mode, environment.prependArguments))
      return "LINK: " + std::string{sanitizer_option_issue_message(*issue)};
    if (const auto issue = validate_msvc_sanitizer_options(mode, environment.appendArguments))
      return "_LINK_: " + std::string{sanitizer_option_issue_message(*issue)};
    return {};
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
