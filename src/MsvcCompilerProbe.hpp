#ifndef VIX_ENGINE_MSVC_COMPILER_PROBE_HPP
#define VIX_ENGINE_MSVC_COMPILER_PROBE_HPP
#include "MsvcCompilerFacts.hpp"
#include "CompilerProbeInputs.hpp"
#include "NativeLtoTools.hpp"

namespace vix::engine::native::detail
{
  [[nodiscard]] NativeLtoTools observe_msvc_compiler_programs(const std::filesystem::path &compiler,
      InputFingerprintSession &inputs, NativeLanguage language);
  // Finite adjacent linker/runtime candidates; no SDK scan or loader-closure claim.
  [[nodiscard]] NativeLtoTools observe_msvc_linker_programs(const std::filesystem::path &linker,
      InputFingerprintSession &inputs, bool debug);
  // This observes an already selected executable. Discovery, installation,
  // scheduling and user builds remain with their existing Engine owners.
  [[nodiscard]] std::optional<MsvcCompilerFacts> observe_msvc_compiler_facts(
      const std::string &compiler, const std::filesystem::path &projectRoot,
      NativeLanguage language, NativeToolchainProbeMode mode,
      const process::ObservationOptions *observation, const NativeToolchainEnvironment *environment,
      CompilerProbeInputs &inputs, std::string &issue);
}
#endif
