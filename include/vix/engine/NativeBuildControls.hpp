#ifndef VIX_ENGINE_NATIVE_BUILD_CONTROLS_HPP
#define VIX_ENGINE_NATIVE_BUILD_CONTROLS_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <vix/engine/SanitizerMode.hpp>

namespace vix::engine::native
{
  struct NativeSourcePlatform;
  enum class NativeArtifactKind
  {
    preprocessed, assembly, object, artifact, dependencies, disassembly, link_map
  };
  [[nodiscard]] std::string_view to_string(NativeArtifactKind kind) noexcept;

  struct NativeArtifactSelection
  {
    std::vector<NativeArtifactKind> kinds;
    std::string diagnostic;
    [[nodiscard]] bool valid() const noexcept { return diagnostic.empty() && !kinds.empty(); }
  };
  // Literal comma-separated category names. Repetition is idempotent and
  // canonical ordering is independent of the order of request fragments.
  [[nodiscard]] NativeArtifactSelection parse_native_artifact_selection(std::string_view value);

  struct NativeBuildControls
  {
    // Absence preserves ordinary build behavior. An explicit empty list is invalid.
    std::optional<std::vector<NativeArtifactKind>> emit;
    std::vector<std::string> compilerArguments;
    std::vector<std::string> linkerArguments;
    // Return operation-owned input/publication snapshots for dependent builds.
    // This is not a CLI option, persistent cache key or authentication claim.
    bool retainInputSnapshots{false};
    // Optional tooling metadata from the actual native command builder, also
    // for cached objects. Does not change artifact identity or request work.
    bool retainCompileCommands{false};
    [[nodiscard]] bool empty() const noexcept
    { return !emit && compilerArguments.empty() && linkerArguments.empty() && !retainInputSnapshots && !retainCompileCommands; }
  };

  struct NativeEmittedArtifact
  {
    NativeArtifactKind category{NativeArtifactKind::artifact};
    std::string target;
    std::filesystem::path source;
    std::filesystem::path path;
    std::string producer;
    std::string toolchainIdentity;
    std::string profile;
    std::string configurationIdentity;
    std::vector<std::string> command;
    // Exact size and FNV-1a content identity, using Engine's existing file
    // observation contract. This is not package authentication or an ABI promise.
    std::string contentIdentity;
    // Present when source names an inspected machine artifact, using the
    // SHA-256 identity actually observed by the inspection task.
    std::string sourceContentIdentity;
  };

  [[nodiscard]] bool requests_native_artifact(const NativeBuildControls &controls, NativeArtifactKind kind) noexcept;
  [[nodiscard]] bool native_emission_requires_final_artifact(const NativeBuildControls &controls) noexcept;
  // Explicit or inherited driver option policy only; this does not establish runtime availability
  // or suppress validation of the actual linker inputs and published output.
  [[nodiscard]] bool native_disables_default_libraries(const NativeBuildControls &controls,
      const std::vector<std::string> &inheritedArguments = {}) noexcept;
  // Explicit object+disassembly inspects each selected object's machine code,
  // without implying linkage. Disassembly alone retains final-artifact semantics.
  [[nodiscard]] bool native_disassembly_uses_objects(const NativeBuildControls &controls) noexcept;
  [[nodiscard]] std::string native_build_controls_issue(const NativeBuildControls &controls);
  // Dispatch an already observed compiler command dialect. Validation is pure;
  // availability of tools, SDKs, sanitizers and output backends is checked by
  // the build planner. Unknown dialects are never treated as GNU implicitly.
  [[nodiscard]] std::string native_toolchain_build_controls_issue(const NativeBuildControls &controls,
      SanitizerMode mode, std::string_view compilerFamily);
  // Pure final-stage dialect gate. Compiler/SDK availability and input facts
  // remain separate admission checks; this function performs no observation.
  [[nodiscard]] std::string native_final_artifact_toolchain_issue(
      const NativeSourcePlatform &platform, std::string_view compilerFamily);
  // Pure capability validation of the current GCC/Clang backend, before
  // starting host tools or generators. Target-specific requirements follow
  // normal target resolution; no process or filesystem read occurs here.
  [[nodiscard]] std::string gnu_native_build_controls_issue(const NativeBuildControls &controls, SanitizerMode mode);
  // Target-stage admission shared by Engine and its frontends. This is a
  // pure backend restriction check, not a probe or a runtime-availability claim.
  // Final archive versus linker support is checked after target resolution.
  // Driver argument safety and target-specific requirements are validated too
  // by the normal planning pipeline; an empty result alone is not a build proof.
  [[nodiscard]] std::string gnu_native_target_capability_issue(const NativeSourcePlatform &platform,
      const NativeBuildControls &controls, SanitizerMode mode, bool compilerCheck = false);

}
#endif
