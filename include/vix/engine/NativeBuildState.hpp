#ifndef VIX_ENGINE_NATIVE_BUILD_STATE_HPP
#define VIX_ENGINE_NATIVE_BUILD_STATE_HPP

#include <filesystem>
#include <cstdint>
#include <string>
#include <string_view>
#include <map>
#include <optional>

#include <vix/engine/SanitizerMode.hpp>

namespace vix::engine::native
{
  // Observed compiler data-layout facts, not a complete runtime or C++ ABI.
  // Zero and "unknown" mean no compatible host-execution claim can be made.
  struct NativeDataLayout
  {
    std::uint32_t pointerBytes{0};
    std::uint32_t longBytes{0};
    std::uint32_t charBits{0};
    std::string byteOrder{"unknown"};
    std::string armCallingConvention{"unknown"};
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::string identity() const;
    bool operator==(const NativeDataLayout &) const = default;
  };

  struct NativeToolchainIdentity
  {
    std::string compilerPath;
    std::string compilerFamily;
    std::string compilerVersion;
    std::string compilerTarget;
    std::uintmax_t executableSize{0};
    std::int64_t executableMtimeTicks{0};
    bool executableStatAvailable{false};
    std::string cxxStandardLibrary;
    std::string libstdcxxAbi;
    std::string buildEnvironmentIdentity{};
    // Existing local content fingerprint, not an authentication claim.
    std::string executableContentIdentity{};
    NativeDataLayout dataLayout{};
    // Finite observed inputs to the compiler's metadata probe, not a complete
    // SDK/runtime closure. Bytes authorize persistent reuse; native observations
    // bind those facts to this operation and are rechecked before publication.
    std::map<std::filesystem::path, std::string> probeInputHashes{};
    std::map<std::filesystem::path, std::string> probeObservations{};
    // SHA-256 of macro directives and continuations retained from the existing
    // metadata probe, excluding unrelated wrapper progress messages. Captures
    // observed wrapper/predefine changes beyond the
    // separately interpreted ABI facts; not a hermetic compiler-input closure.
    std::string predefinedMacrosIdentity{};
    // Explicit logical SDK locator, not a claim of complete SDK/ABI discovery.
    std::filesystem::path sysroot{};
    // Driver-reported SDK locator and its canonical binding. Either may be
    // present for a preconfigured wrapper without an explicit request sysroot.
    std::optional<std::filesystem::path> observedSysroot{};
    std::optional<std::filesystem::path> resolvedSysroot{};
    // Finite frontend choices printed by the driver for metadata preprocessing.
    // Stage-specific execution tools are bound by the native planner. Neither
    // observation claims a hermetic
    // closure of plugins, dynamically loaded libraries or undeclared wrappers.
    std::string compilerProgramsIdentity{};
    // Bounded setup/observation failure; empty after a successful observation.
    std::string compilerProgramsIssue{};
  };

  struct NativeBuildStateContext
  {
    std::string id;
    std::string configuration;
    std::string platform;
    NativeToolchainIdentity toolchain;
    std::string generator;
    vix::engine::SanitizerMode diagnosticMode{vix::engine::SanitizerMode::None};
    std::filesystem::path projectRoot;
    std::filesystem::path root;
    std::filesystem::path generatedSourceDir;
    std::filesystem::path backendDir;
    std::filesystem::path metadataPath;
    std::filesystem::path configuredInputSignaturePath;
    std::filesystem::path snapshotCachePath;
  };

  [[nodiscard]] NativeBuildStateContext make_native_build_state_context(
      const std::filesystem::path &projectRoot, std::string_view configuration,
      std::string_view platform, const NativeToolchainIdentity &toolchain,
      std::string_view generator,
      vix::engine::SanitizerMode diagnosticMode);

  [[nodiscard]] std::filesystem::path native_build_state_root(
      const std::filesystem::path &projectRoot);

  [[nodiscard]] std::filesystem::path native_toolchain_identity_cache_path(
      const std::filesystem::path &projectRoot);

  [[nodiscard]] bool reset_native_build_state_context(
      const NativeBuildStateContext &context, std::string &error);

  [[nodiscard]] std::string native_build_context_metadata(
      const NativeBuildStateContext &context, std::string_view generatedInputDigest);
}

#endif
