#ifndef VIX_ENGINE_MSVC_NATIVE_LINK_COMMAND_HPP
#define VIX_ENGINE_MSVC_NATIVE_LINK_COMMAND_HPP
#include <vix/engine/CompilationPolicy.hpp>
#include <vix/engine/NativeLinkOptions.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace vix::engine::native::detail
{
  struct MsvcNativeLinkCommandInput
  {
    std::filesystem::path linker, output;
    NativeSourcePlatform platform;
    TargetKind kind{TargetKind::executable};
    std::string profile{"debug"};
    SanitizerMode sanitizer{SanitizerMode::None};
    // Fully resolved operands, in significant link order. Library discovery,
    // default-library directives and fingerprints belong to input admission.
    std::vector<std::filesystem::path> operands;
    std::vector<std::string> options;
    std::optional<std::filesystem::path> importLibrary, programDatabase, linkMap;
  };
  struct MsvcNativeLinkCommand
  {
    std::vector<std::string> arguments;
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty() && !arguments.empty(); }
  };
  // Pure LINK-dialect construction, also usable for a compatible lld-link.
  // This neither authorizes implicit runtime inputs nor publishes outputs.
  // /IMPLIB names a potential output: LINK does not produce it without exports.
  inline MsvcNativeLinkCommand make_msvc_native_link_command(const MsvcNativeLinkCommandInput &input)
  {
    namespace fs = std::filesystem;
    const auto reject = [](std::string issue) { return MsvcNativeLinkCommand{{}, std::move(issue)}; };
    if (input.platform.operatingSystem != NativeOperatingSystem::windows || !input.platform.architecture)
      return reject("MSVC linkage requires an explicit Windows target architecture");
    const auto machine = *input.platform.architecture == NativeArchitecture::x86_32 ? "X86" :
        *input.platform.architecture == NativeArchitecture::x86_64 ? "X64" :
        *input.platform.architecture == NativeArchitecture::aarch64 ? "ARM64" : "";
    if (!*machine) return reject("unsupported MSVC link target architecture");
    if (input.kind != TargetKind::executable && input.kind != TargetKind::shared_library)
      return reject("MSVC LINK requires an executable or shared-library target, not an archive or interface");
    const auto policy = resolve_msvc_compilation_policy(input.profile, input.sanitizer);
    if (!policy) return reject("unsupported MSVC link profile or sanitizer policy");
    const bool debug = input.profile != "release";
    if (input.programDatabase.has_value() != debug)
      return reject("MSVC debug linkage requires an explicit PDB output; Release does not implicitly publish a PDB");
    if (input.importLibrary && input.kind != TargetKind::shared_library)
      return reject("an import-library output requires a shared-library target");
    if (input.operands.empty() || input.operands.size() > 8192)
      return reject("MSVC linkage requires between 1 and 8192 resolved operands");
    if (const auto issue = validate_msvc_native_link_options(input.options)) return reject(issue->message);
    if (const auto issue = validate_msvc_sanitizer_options(input.sanitizer, input.options)) return reject(std::string{sanitizer_option_issue_message(*issue)});
    const auto validPath = [](const fs::path &path) {
      return path.is_absolute() && path.has_filename() && path.native().size() <= 32766 &&
          path.filename() != "." && path.filename() != ".." &&
          path.native().find(fs::path::value_type{}) == fs::path::string_type::npos;
    };
    if (!validPath(input.linker)) return reject("MSVC linkage requires an absolute selected linker path without NUL");
    std::size_t units = input.linker.native().size();
    for (const auto &operand : input.operands)
    {
      if (operand.native().size() > 262144 - units) return reject("MSVC link paths exceed their bounded argument budget");
      units += operand.native().size();
    }
    std::set<fs::path> outputs;
    for (const auto *path : {&input.output, input.importLibrary ? &*input.importLibrary : nullptr,
        input.programDatabase ? &*input.programDatabase : nullptr, input.linkMap ? &*input.linkMap : nullptr})
      if (path && (!validPath(*path) || !outputs.insert(path->lexically_normal()).second ||
          path->lexically_normal() == input.linker.lexically_normal()))
        return reject("MSVC output paths must be absolute, distinct files separate from the selected linker");
    const auto text = [](const fs::path &path) { const auto bytes = path.u8string(); return std::string{bytes.begin(), bytes.end()}; };
    MsvcNativeLinkCommand result;
    result.arguments = {text(input.linker), "/NOLOGO", "/INCREMENTAL:NO", std::string{"/MACHINE:"} + machine};
    result.arguments.insert(result.arguments.end(), policy->linkOptions.begin(), policy->linkOptions.end());
    // Uninstrumented builds must not acquire hidden ASan libraries through
    // LINK's default inference. Address builds explicitly retain that closure.
    if (input.sanitizer == SanitizerMode::None) result.arguments.push_back("/INFERASANLIBS:NO");
    if (input.kind == TargetKind::shared_library) result.arguments.push_back("/DLL");
    for (const auto &operand : input.operands)
    {
      if (!validPath(operand) || outputs.contains(operand.lexically_normal()))
        return reject("MSVC link operands must be absolute files distinct from every output");
      result.arguments.push_back(text(operand));
    }
    result.arguments.insert(result.arguments.end(), input.options.begin(), input.options.end());
    result.arguments.push_back("/OUT:" + text(input.output));
    if (input.importLibrary) result.arguments.push_back("/IMPLIB:" + text(*input.importLibrary));
    if (input.programDatabase)
    {
      result.arguments.push_back("/PDB:" + text(*input.programDatabase));
      // Do not bake an operation's private staging directory into a PE image.
      result.arguments.push_back("/PDBALTPATH:%_PDB%");
    }
    if (input.linkMap) result.arguments.push_back("/MAP:" + text(*input.linkMap));
    std::size_t bytes = 0;
    for (const auto &argument : result.arguments)
    {
      if (argument.size() > 1024 * 1024 - bytes) return reject("MSVC link command exceeds its 1 MiB argument budget");
      bytes += argument.size();
    }
    return result;
  }
}
#endif
