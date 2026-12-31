#ifndef VIX_ENGINE_NATIVE_TOOLCHAIN_HPP
#define VIX_ENGINE_NATIVE_TOOLCHAIN_HPP
#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeProject.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/Diagnostic.hpp>
namespace vix::engine { class InputFingerprintSession; }
namespace vix::engine::native
{
  // Common observation failures, before comparing a compiler with a requested
  // target/SDK. Does not execute a tool or infer an unavailable backend cause.
  [[nodiscard]] std::optional<vix::diagnostics::Diagnostic> native_toolchain_observation_diagnostic(
      const NativeToolchainIdentity &identity, NativeLanguage language);
  // Compiler-only probing establishes no standard-library or SDK ABI facts.
  enum class NativeToolchainProbeMode { standard_library, compiler_only };
  // Required facts after backend admission. Windows final linkage can first
  // use a compiler-only dialect probe before obtaining these runtime facts.
  [[nodiscard]] NativeToolchainProbeMode native_toolchain_probe_mode(
      const NativeSourcePlatform &platform, bool linkRequired, bool disableDefaultLibraries);
  // Admission using already observed compiler/SDK facts only. Successful
  // admission does not certify runtime deployment or execution; final links
  // must still observe and validate their actual runtime inputs.
  [[nodiscard]] std::string native_toolchain_instrumentation_issue(
      const NativeToolchainIdentity &identity, SanitizerMode mode);
  // Compare reported GNU-compatible driver facts and the observed conventional
  // target data model, not runtime/SDK availability or complete ABI compatibility.
  [[nodiscard]] bool native_gnu_toolchain_matches(const NativeToolchainIdentity &identity,
      const NativeSourcePlatform &platform);
  // MSVC-compatible driver facts and the conventional Windows data model.
  // Matching does not establish SDK/runtime availability or backend admission.
  [[nodiscard]] bool native_msvc_toolchain_matches(const NativeToolchainIdentity &identity,
      const NativeSourcePlatform &platform);
  // Dispatch the observed command dialect without changing either dialect's
  // admission contract. This is a fact comparison, not a build capability probe.
  [[nodiscard]] bool native_toolchain_matches(const NativeToolchainIdentity &identity,
      const NativeSourcePlatform &platform);
  // Compiler triples are distinct from Engine's architecture-OS platform IDs.
  [[nodiscard]] NativeSourcePlatform native_source_platform_from_compiler_target(std::string_view triple);
  // Compare known target spellings, allowing only an optional vendor field to
  // differ. Architecture, OS version, ABI, Android API and WASI environment
  // remain significant. This does not establish binary/runtime compatibility.
  [[nodiscard]] bool native_compiler_targets_equivalent(std::string_view declared, std::string_view observed);
  [[nodiscard]] bool native_linux_toolchain_matches(const NativeToolchainIdentity &identity,
      const NativeSourcePlatform &platform);
  // One compiler identity representation for native planners and frontends.
  [[nodiscard]] std::string native_toolchain_identity_material(const NativeToolchainIdentity &identity);
  // GNU-compatible Linux/macOS and MSVC Windows host execution gate. Matching the observed
  // host data model does not establish SDK or runtime availability.
  [[nodiscard]] bool native_host_toolchain_compatible(const NativeToolchainIdentity &identity);
  // Compatibility entry point retaining its Linux-only contract.
  [[nodiscard]] bool native_linux_host_toolchain_compatible(const NativeToolchainIdentity &identity);
  // An empty selection uses CXX/CC for the selected language, then the platform
  // default driver. Language-specific observations have separate cache records.
  // Optional fingerprints belong to this planning phase only; execution and
  // publication require fresh observations.
  [[nodiscard]] NativeToolchainIdentity native_toolchain_identity(
      const std::filesystem::path &projectRoot, std::string_view compiler = {},
      const process::ObservationOptions *observation = nullptr,
      NativeLanguage language = NativeLanguage::cxx,
      const NativeToolchainEnvironment *environment = nullptr,
      const std::filesystem::path &stateDirectory = {},
      InputFingerprintSession *fingerprints = nullptr,
      NativeToolchainProbeMode mode = NativeToolchainProbeMode::standard_library,
      const std::filesystem::path &sysroot = {});
}
#endif
