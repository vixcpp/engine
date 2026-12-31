#ifndef VIX_ENGINE_BOOTSTRAP_NATIVE_INPUTS_HPP
#define VIX_ENGINE_BOOTSTRAP_NATIVE_INPUTS_HPP

#include <vix/engine/BootstrapRecipe.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ToolIdentity.hpp>
#include "NativeLtoTools.hpp"
#include "NativeDriverLinkInputs.hpp"
#include <map>

namespace vix::engine::bootstrap::native_inputs
{
  struct Observation
  {
    native::NativeToolchainIdentity toolchain;
    std::vector<native::NativeConfigurationInput> files;
    std::map<std::filesystem::path, std::string> witnesses;
    std::string issue;
  };

  // Aggregate the existing Engine observations. This resolves no project,
  // schedules no build, materializes no objects and implements no tool parser.
  inline Observation observe(const RecipeNativeInputs &request,
      const std::vector<std::string> &command, const std::filesystem::path &working,
      const std::filesystem::path &state, const native::NativeToolchainEnvironment *environment,
      const process::ObservationOptions &options)
  {
    namespace fs = std::filesystem;
    Observation result;
    InputFingerprintSession inputs;
    const auto language = request.language == RecipeSourceLanguage::c ? native::NativeLanguage::c : native::NativeLanguage::cxx;
    const auto compiler = request.compiler;
    const auto sysroot = request.sysroot.empty() ? fs::path{} : path_from_utf8(request.sysroot);
    result.toolchain = native::native_toolchain_identity(working, compiler, &options, language, environment, state,
        &inputs, native::NativeToolchainProbeMode::standard_library, sysroot);
    if (!native::native_host_toolchain_compatible(result.toolchain))
    { result.issue = "bootstrap compiler/SDK observations do not establish a compatible native host"; return result; }
    if (result.toolchain.compilerFamily != request.compilerFamily || result.toolchain.compilerTarget != request.compilerTarget ||
        sha256_hex(result.toolchain.dataLayout.identity()) != request.dataLayout ||
        result.toolchain.cxxStandardLibrary != request.standardLibrary || result.toolchain.libstdcxxAbi != request.standardLibraryAbi)
    { result.issue = "bootstrap native toolchain does not match its declared compatibility context"; return result; }
    result.witnesses = result.toolchain.probeObservations;
    const auto retain = [&](const auto &records) {
      for (const auto &[path, identity] : records)
      {
        const auto [previous, inserted] = result.witnesses.emplace(path, identity);
        if (!inserted && previous->second != identity) return false;
      }
      return true;
    };
    for (const auto &[path, hash] : result.toolchain.probeInputHashes)
      result.files.push_back({path, hash});
    const auto tools = native::detail::observe_native_driver_tools(compiler, language, working, request.toolOptions,
        request.linking, request.interprocedural, request.compilerFamily, request.compilerTarget, &options, &inputs,
        environment, sysroot, native::NativeArtifactKind::object);
    if (!tools.valid() || !retain(tools.observations))
    { result.issue = tools.issue.empty() ? "bootstrap execution tools changed during observation" : tools.issue; return result; }
    result.files.insert(result.files.end(), tools.inputs.begin(), tools.inputs.end());
    if (request.linking)
    {
      if (request.compilerFamily == "msvc")
      { result.issue = "bootstrap native-input link proof requires a qualified GNU-compatible driver profile"; return result; }
      std::map<fs::path, std::string> linkerWitnesses;
      const auto linker = linker_file_identity(compiler, request.linkerSelection, request.toolOptions, &options,
          working, environment, &inputs, &linkerWitnesses, true, request.compilerTarget, LinkerIdentityEvidence::driver_command);
      if (linker.starts_with("unresolved") || linker.starts_with("unreadable") ||
          linker.starts_with("unstable-or-unreadable") || !retain(linkerWitnesses))
      { result.issue = "cannot retain stable bootstrap linker observations"; return result; }
      std::vector<fs::path> operands;
      for (const auto &operand : request.operands) operands.push_back(path_from_utf8(operand));
      const auto runtime = native::detail::observe_native_driver_link_inputs(command, operands, working,
          native::native_source_platform_from_compiler_target(request.compilerTarget), inputs, &options, environment);
      if (!runtime.valid() || !retain(runtime.observations))
      { result.issue = runtime.issue.empty() ? "bootstrap runtime inputs changed during observation" : runtime.issue; return result; }
      result.files.insert(result.files.end(), runtime.files.begin(), runtime.files.end());
    }
    for (const auto &[path, expected] : result.witnesses)
      if (inputs.file_observation_identity(path, !expected.starts_with("native-file-binding-v1:")) != std::optional{expected})
      { result.issue = "bootstrap native input changed during tool/runtime observation"; return result; }
    if (!inputs.valid()) result.issue = "bootstrap native input observation was invalidated";
    return result;
  }
}
#endif
