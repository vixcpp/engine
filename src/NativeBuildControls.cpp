#include <vix/engine/NativeBuildControls.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <algorithm>
#include <array>
#include <vix/engine/NativeLinkOptions.hpp>
#include <vix/engine/CompilationPolicy.hpp>
#include "NativeCompilerArguments.hpp"

namespace vix::engine::native
{
  namespace
  {
    constexpr std::array categories{NativeArtifactKind::preprocessed, NativeArtifactKind::assembly,
        NativeArtifactKind::object, NativeArtifactKind::artifact, NativeArtifactKind::dependencies,
        NativeArtifactKind::disassembly, NativeArtifactKind::link_map};
  }
  std::string native_final_artifact_toolchain_issue(const NativeSourcePlatform &platform, std::string_view compilerFamily)
  {
    if (platform.operatingSystem == NativeOperatingSystem::windows && compilerFamily != "msvc")
      return "Windows final artifacts require the MSVC command backend; GNU-compatible Windows drivers support intermediate-only emission";
    return {};
  }
  std::string_view to_string(NativeArtifactKind kind) noexcept
  {
    switch (kind)
    {
    case NativeArtifactKind::preprocessed: return "preprocessed";
    case NativeArtifactKind::assembly: return "assembly";
    case NativeArtifactKind::object: return "object";
    case NativeArtifactKind::artifact: return "artifact";
    case NativeArtifactKind::dependencies: return "dependencies";
    case NativeArtifactKind::disassembly: return "disassembly";
    case NativeArtifactKind::link_map: return "link-map";
    }
    return "unknown";
  }
  NativeArtifactSelection parse_native_artifact_selection(std::string_view value)
  {
    NativeArtifactSelection result;
    if (value.size() > 4096) { result.diagnostic = "artifact selection exceeds 4096 bytes"; return result; }
    while (true)
    {
      const auto comma = value.find(',');
      const auto name = value.substr(0, comma);
      if (name == "all") result.kinds.insert(result.kinds.end(), categories.begin(), categories.begin() + 4);
      else
      {
        const auto found = std::find_if(categories.begin(), categories.end(), [&](auto kind) { return to_string(kind) == name; });
        if (found == categories.end())
        { result.kinds.clear(); result.diagnostic = name.empty() ? "artifact category must not be empty" : "unknown artifact category; use preprocessed, assembly, object, artifact, dependencies, disassembly, or link-map"; return result; }
        result.kinds.push_back(*found);
      }
      if (comma == value.npos) break;
      value.remove_prefix(comma + 1);
    }
    std::sort(result.kinds.begin(), result.kinds.end());
    result.kinds.erase(std::unique(result.kinds.begin(), result.kinds.end()), result.kinds.end());
    return result;
  }
  bool requests_native_artifact(const NativeBuildControls &controls, NativeArtifactKind kind) noexcept
  { return controls.emit && std::find(controls.emit->begin(), controls.emit->end(), kind) != controls.emit->end(); }

  bool native_emission_requires_final_artifact(const NativeBuildControls &controls) noexcept
  {
    return !controls.emit || requests_native_artifact(controls, NativeArtifactKind::artifact) ||
        requests_native_artifact(controls, NativeArtifactKind::link_map) ||
        (requests_native_artifact(controls, NativeArtifactKind::disassembly) && !native_disassembly_uses_objects(controls));
  }
  bool native_disables_default_libraries(const NativeBuildControls &controls, const std::vector<std::string> &inheritedArguments) noexcept
  {
    for (const auto *arguments : {&controls.linkerArguments, &inheritedArguments})
      if (std::any_of(arguments->begin(), arguments->end(), [](const auto &option) { return option == "-nostdlib" || option == "-nodefaultlibs"; })) return true;
    return false;
  }
  bool native_disassembly_uses_objects(const NativeBuildControls &controls) noexcept
  {
    return requests_native_artifact(controls, NativeArtifactKind::object) &&
        requests_native_artifact(controls, NativeArtifactKind::disassembly) &&
        !requests_native_artifact(controls, NativeArtifactKind::artifact) &&
        !requests_native_artifact(controls, NativeArtifactKind::link_map);
  }

  std::string native_build_controls_issue(const NativeBuildControls &controls)
  {
    if (controls.emit)
    {
      if (controls.emit->empty() || controls.emit->size() > categories.size()) return "artifact selection must contain between one and seven categories";
      for (const auto kind : *controls.emit)
        if (std::find(categories.begin(), categories.end(), kind) == categories.end()) return "unsupported native artifact category";
      if (!controls.linkerArguments.empty() && !native_emission_requires_final_artifact(controls))
        return "linker arguments require emission of a final linked artifact";
    }
    std::size_t bytes = 0;
    for (const auto *arguments : {&controls.compilerArguments, &controls.linkerArguments})
    {
      if (arguments->size() > 4096) return "native tool arguments exceed 4096 entries";
      for (const auto &argument : *arguments)
      {
        if (argument.empty() || argument.find('\0') != std::string::npos) return "native tool arguments must be nonempty and contain no NUL";
        if (argument.size() > 1024 * 1024 - bytes) return "native tool arguments exceed 1 MiB";
        bytes += argument.size();
      }
    }
    return {};
  }
  std::string gnu_native_build_controls_issue(const NativeBuildControls &controls, SanitizerMode mode)
  {
    if (const auto issue = native_build_controls_issue(controls); !issue.empty()) return issue;
    if (const auto parsed = detail::resolve_native_compiler_arguments(controls.compilerArguments, {}, "gcc"); !parsed.issue.empty()) return parsed.issue;
    if (const auto issue = validate_gnu_native_link_options(controls.linkerArguments)) return "linker arguments: " + issue->message;
    for (const auto &argument : controls.linkerArguments)
      if (argument.starts_with("-B") || (argument.starts_with("-fuse-ld=") &&
          argument.find_first_of("/\\", 9) != std::string::npos && !std::filesystem::path{argument.substr(9)}.is_absolute()))
        return "native linker arguments cannot add tool search roots or ambiguous relative tool paths; select a toolchain explicitly";
    for (const auto *arguments : {&controls.compilerArguments, &controls.linkerArguments})
      if (const auto issue = validate_gnu_sanitizer_options(mode, *arguments)) return std::string{sanitizer_option_issue_message(*issue)};
    return {};
  }
  std::string native_toolchain_build_controls_issue(const NativeBuildControls &controls, SanitizerMode mode,
      std::string_view compilerFamily)
  {
    if (compilerFamily == "gcc" || compilerFamily == "clang" || compilerFamily == "apple-clang")
      return gnu_native_build_controls_issue(controls, mode);
    if (compilerFamily != "msvc") return "unsupported native compiler command dialect";
    if (const auto issue = native_build_controls_issue(controls); !issue.empty()) return issue;
    if (!resolve_msvc_compilation_policy("debug", mode)) return "selected sanitizer policy is unsupported by the MSVC command dialect";
    if (const auto parsed = detail::resolve_native_compiler_arguments(controls.compilerArguments, {}, compilerFamily); !parsed.issue.empty()) return parsed.issue;
    if (const auto issue = validate_msvc_sanitizer_options(mode, controls.compilerArguments))
      return std::string{sanitizer_option_issue_message(*issue)};
    if (const auto issue = validate_msvc_native_link_options(controls.linkerArguments)) return "linker arguments: " + issue->message;
    return {};
  }
  std::string gnu_native_target_capability_issue(const NativeSourcePlatform &platform,
      const NativeBuildControls &controls, SanitizerMode mode, bool compilerCheck)
  {
    if (const auto issue = native_build_controls_issue(controls); !issue.empty()) return issue;
    if (const auto issue = validate_gnu_sanitizer_options(mode, {})) return std::string{sanitizer_option_issue_message(*issue)};
    if (!platform.operatingSystem || !platform.architecture || to_string(*platform.operatingSystem) == "unknown" ||
        to_string(*platform.architecture) == "unknown")
      return "native target must identify a known operating system and architecture";
    if (platform.operatingSystem == NativeOperatingSystem::android && mode != SanitizerMode::None)
    {
      if (mode == SanitizerMode::Thread && platform.architecture != NativeArchitecture::aarch64 &&
          platform.architecture != NativeArchitecture::x86_64)
        return "Android ThreadSanitizer requires an AArch64 or x86-64 target runtime";
      if (!compilerCheck) return {};
    }
    if (platform.operatingSystem == NativeOperatingSystem::windows)
    {
      if (mode == SanitizerMode::Address && platform.architecture != NativeArchitecture::x86_32 && platform.architecture != NativeArchitecture::x86_64)
        return "MSVC AddressSanitizer requires an x86 or x86-64 target runtime";
      return mode == SanitizerMode::None || mode == SanitizerMode::Address ? std::string{} :
          "selected Windows backend supports only uninstrumented or AddressSanitizer builds";
    }
    if (platform.operatingSystem == NativeOperatingSystem::macos) return {};
    if (platform.operatingSystem != NativeOperatingSystem::linux_ &&
        (mode != SanitizerMode::None || compilerCheck))
      return "non-Linux native targets require intermediate-only or static-archive emission without sanitizers or compiler checks";
    return {};
  }

}
