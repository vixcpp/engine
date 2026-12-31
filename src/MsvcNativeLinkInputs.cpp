#include "MsvcNativeLinkInputs.hpp"
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include "MsvcCoffLinkEvidence.hpp"
#include "MsvcNativeEnvironment.hpp"
#include "NativeLtoTools.hpp"
#include "NativePathBindings.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <chrono>
#include <set>

namespace vix::engine::native::detail
{
  MsvcNativeLinkInputs observe_msvc_native_link_inputs(const std::vector<std::filesystem::path> &operands,
      const std::filesystem::path &projectRoot, const NativeSourcePlatform &platform,
      const std::vector<std::string> &options, InputFingerprintSession &fingerprints,
      const NativeToolchainEnvironment *environment, const process::ObservationOptions *observation,
      const std::filesystem::path &selectedLinkerDirectory)
  {
    namespace fs = std::filesystem;
    MsvcNativeLinkInputs result;
    if (platform.operatingSystem != NativeOperatingSystem::windows ||
        (platform.architecture != NativeArchitecture::x86_32 && platform.architecture != NativeArchitecture::x86_64 &&
            platform.architecture != NativeArchitecture::aarch64) || operands.empty() || operands.size() > 8192)
    { result.issue = "MSVC link input observation requires a supported Windows architecture and bounded existing operands"; return result; }
    if (const auto issue = validate_msvc_native_link_options(options)) { result.issue = issue->message; return result; }
    const auto configured = resolve_msvc_link_environment(projectRoot, environment);
    if (!configured.valid()) { result.issue = configured.issue; return result; }
    if (observation && observation->timeout < std::chrono::milliseconds::zero())
    { result.issue = "MSVC link input observation requires a nonnegative timeout"; return result; }
    const auto started = std::chrono::steady_clock::now();
    const auto timeout = observation && observation->timeout > std::chrono::milliseconds::zero()
        ? std::min(observation->timeout, std::chrono::milliseconds{15000}) : std::chrono::milliseconds{15000};
    std::size_t visits = 0;
    const auto visit = [&] {
      if (observation && ((observation->stopRequested && observation->stopRequested->load()) ||
          (observation->pollStop && observation->pollStop(observation->stopContext))))
      { result.issue = "MSVC link input observation interrupted"; return false; }
      if (++visits > 131072 || std::chrono::steady_clock::now() - started > timeout)
      { result.issue = "MSVC link input observation exceeded its visit/time budget"; return false; }
      return true;
    };
    const auto observe = [&](const fs::path &path, bool follow = true) {
      if (!visit() || path.native().size() > 4096) return false;
      std::error_code error; const auto key = follow ? fs::weakly_canonical(path, error) : path;
      if (error || (!result.observations.contains(key) && result.observations.size() >= 16384)) return false;
      const auto value = fingerprints.file_observation_identity(key, follow); if (!value) return false;
      const auto [old, inserted] = result.observations.emplace(key, *value);
      if (inserted || old->second == *value) return true;
      const bool previousFollow = !vix::engine::detail::is_native_file_binding_identity(old->second);
      if (previousFollow == follow || fingerprints.file_observation_identity(key, previousFollow) != old->second) return false;
      if (follow) old->second = *value;
      return true;
    };
    const auto bindings = [&](const fs::path &path) {
      return observe_native_path_bindings(path, [&](const fs::path &entry, bool follow) { return observe(entry, follow); }, visit, result.issue);
    };
    const auto directory = [&](fs::path path) {
      for (;;)
      {
        if (!observe(path)) return false;
        std::error_code error; if (fs::exists(path, error) && !error) return true;
        if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return false;
        const auto parent = path.parent_path(); if (parent.empty() || parent == path) return false; path = parent;
      }
    };
    const auto failed = [&](std::string message) {
      if (result.issue.empty()) result.issue = std::move(message);
      return result;
    };
    bool noDefaults = false;
    for (const auto *group : {&configured.prependArguments, &options, &configured.appendArguments})
      for (const auto &option : *group) if (msvc_link_option_upper(option) == "/NODEFAULTLIB") noDefaults = true;
    std::set<fs::path> declared;
    for (const auto &operand : operands)
    {
      if (!operand.is_absolute() || operand.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
        return failed("MSVC link operands must be absolute declared paths without NUL");
      declared.insert(normalize_dependency_path(operand));
    }
    std::vector<fs::path> pending(declared.begin(), declared.end());
    std::map<fs::path, std::string> admitted;
    std::set<std::string> libraryRequests;
    constexpr std::uintmax_t fileBytes = 256 * 1024 * 1024, totalBytes = 1024ull * 1024 * 1024;
    std::uintmax_t consumed = 0;
    const auto findLibrary = [&](const std::string &name, bool candidateOnly = false) {
      if (!libraryRequests.insert(name).second) return true;
      const auto rejectLibrary = [&](const char *issue) { result.issue = issue; return false; };
      if (libraryRequests.size() > 4096) return rejectLibrary("MSVC default-library references exceed their observation budget");
      std::error_code error;
#ifndef _WIN32
      if (name.find('\\') != name.npos || name.find(':') != name.npos)
        return rejectLibrary("foreign Windows default-library paths require an explicit host path mapping");
#endif
      fs::path reference{std::u8string{name.begin(), name.end()}};
      if (reference.has_root_name() && !reference.is_absolute()) return rejectLibrary("MSVC default-library reference is drive-relative");
      if (!reference.has_extension()) reference += ".lib";
      std::vector<fs::path> candidates;
      if (reference.is_absolute()) candidates.push_back(reference);
      else if (reference.has_parent_path()) candidates.push_back(projectRoot / reference);
      else for (const auto &root : configured.libraryDirectories) candidates.push_back(root / reference);
      bool found = false;
      for (const auto &candidate : candidates)
      {
        if (!visit() || !bindings(candidate) || !observe(candidate) || !directory(candidate.parent_path()))
          return rejectLibrary("cannot observe MSVC default-library search bindings");
        const auto status = fs::status(candidate, error);
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory || (!error && !fs::exists(status))) continue;
        if (error || !fs::is_regular_file(status)) return rejectLibrary("MSVC default-library provider is not a readable regular file");
        pending.push_back(normalize_dependency_path(candidate)); found = true; break;
      }
      if (!found && candidateOnly) libraryRequests.erase(name);
      else if (!found) result.potentiallyMissingLibraries.push_back(name);
      return found;
    };
    std::optional<bool> selectedInference;
    for (const auto &option : options)
    {
      const auto upper = msvc_link_option_upper(option);
      if (upper == "/INFERASANLIBS") selectedInference = true;
      else if (upper == "/INFERASANLIBS:NO") selectedInference = false;
    }
    if (selectedInference)
      if (const auto issue = msvc_link_environment_sanitizer_issue(configured,
          *selectedInference ? SanitizerMode::Address : SanitizerMode::None); !issue.empty()) return failed(issue);
    bool inferAddress = false;
    for (const auto *group : {&configured.prependArguments, &options, &configured.appendArguments})
      for (const auto &option : *group)
      {
        const auto upper = msvc_link_option_upper(option);
        if (upper == "/INFERASANLIBS") inferAddress = true;
        else if (upper == "/INFERASANLIBS:NO") inferAddress = false;
      }
    if (inferAddress)
    {
      if (platform.architecture != NativeArchitecture::x86_32 && platform.architecture != NativeArchitecture::x86_64)
        return failed("MSVC AddressSanitizer requires an x86 or x86-64 runtime");
      const std::string arch = platform.architecture == NativeArchitecture::x86_32 ? "i386" : "x86_64";
      std::set<std::string> available;
      // Finite documented runtime families, including pre-17.7 layouts. These
      // are conservative candidates, not a claim to emulate LINK's inference.
      for (const auto *family : {"dynamic", "dynamic_runtime_thunk", "static_runtime_thunk", "", "cxx", "dbg", "cxx_dbg",
          "dll_thunk", "dbg_dll_thunk", "dbg_dynamic", "dbg_dynamic_runtime_thunk"})
      {
        const auto name = std::string{"clang_rt.asan"} + (*family ? "_" + std::string{family} : "") + "-" + arch;
        if (findLibrary(name + ".lib", true)) available.insert(family);
        if (!result.issue.empty()) return result;
      }
      const bool modern = available.contains("dynamic") &&
          (available.contains("dynamic_runtime_thunk") || available.contains("static_runtime_thunk"));
      const bool legacy = (available.contains("") && available.contains("cxx")) ||
          (available.contains("dbg") && available.contains("cxx_dbg")) || available.contains("dll_thunk") || available.contains("dbg_dll_thunk") ||
          (available.contains("dbg_dynamic") && available.contains("dbg_dynamic_runtime_thunk"));
      if (!modern && !legacy) return failed("selected MSVC tool environment does not provide a compatible AddressSanitizer runtime library family");
      std::vector<fs::path> roots; std::set<fs::path> uniqueRoots;
      if (!selectedLinkerDirectory.empty())
      {
        if (!selectedLinkerDirectory.is_absolute()) return failed("MSVC sanitizer linker directory must be absolute");
        roots.push_back(selectedLinkerDirectory); uniqueRoots.insert(selectedLinkerDirectory);
      }
      roots.insert(roots.end(), configured.libraryDirectories.begin(), configured.libraryDirectories.end());
      if (const auto selectedPath = native_environment_value(environment, "PATH"))
      {
        if (selectedPath->size() > 32767) return failed("MSVC sanitizer PATH exceeds its bounded search policy");
#ifdef _WIN32
        constexpr char separator = ';';
#else
        constexpr char separator = ':';
#endif
        std::size_t begin = 0;
        while (begin <= selectedPath->size())
        {
          if (roots.size() >= 192) return failed("MSVC sanitizer search exceeds 192 roots");
          const auto end = selectedPath->find(separator, begin);
          auto part = selectedPath->substr(begin, end == selectedPath->npos ? selectedPath->size() - begin : end - begin);
          if (part.size() >= 2 && part.front() == '"' && part.back() == '"') part = part.substr(1, part.size() - 2);
          auto directoryPath = fs::path{std::u8string{part.begin(), part.end()}};
          if (!directoryPath.is_absolute()) directoryPath = projectRoot / directoryPath;
          if (uniqueRoots.insert(directoryPath).second) roots.push_back(directoryPath);
          if (end == selectedPath->npos) break;
          begin = end + 1;
        }
      }
      bool dllFound = false;
      for (const auto *family : {"dynamic", "dbg_dynamic"})
      {
        if (!available.contains(family)) continue;
        const auto name = "clang_rt.asan_" + std::string{family} + "-" + arch + ".dll";
        bool found = false;
        for (const auto &root : roots)
        {
          const auto file = root / fs::path{std::u8string{name.begin(), name.end()}};
          if (!visit() || !bindings(file) || !observe(file) || !directory(root)) return failed("cannot observe MSVC sanitizer runtime DLL lookup");
          std::error_code error; const auto status = fs::status(file, error);
          if (error == std::errc::no_such_file_or_directory || (!error && !fs::exists(status))) continue;
          if (error || !fs::is_regular_file(status)) return failed("MSVC sanitizer runtime DLL is not a regular file");
          const auto size = fs::file_size(file, error);
          if (error || size > fileBytes || size > totalBytes - consumed) return failed("MSVC sanitizer runtime DLL exceeds its content budget");
          const auto input = observe_native_tool_file(file, fingerprints, std::min(fileBytes, totalBytes - consumed));
          if (!input) return failed("cannot retain MSVC sanitizer runtime DLL content");
          const auto info = inspect_native_artifact(file);
          if (!native_artifact_target_issue(info, platform).empty() || info.archive || info.machines.empty() ||
              info.peImages.size() != 1 || !info.peImages.front().dynamicLibrary ||
              std::any_of(info.machines.begin(), info.machines.end(), [](const auto &machine) { return machine.format != NativeObjectFormat::pe; }))
            return failed("MSVC sanitizer runtime DLL does not match the selected target");
          consumed += size; result.files.push_back(*input); found = true; break;
        }
        if (!found) return failed("selected MSVC tool environment does not provide its AddressSanitizer runtime DLL");
        dllFound = true;
      }
      if (modern && !dllFound) return failed("selected MSVC AddressSanitizer dynamic runtime DLL is unavailable");
    }
    for (std::size_t index = 0; index < pending.size(); ++index)
    {
      const auto path = pending[index];
      // Explicit operands do not perform a library-name search in their parent.
      // Their file identity and alias bindings suffice; unrelated outputs in
      // the same build directory must not masquerade as changed link inputs.
      // Implicit candidate directories retain their ordered search witnesses.
      if (!visit() || !bindings(path) || !observe(path) || (!declared.contains(path) && !directory(path.parent_path())))
        return failed("cannot observe MSVC link input path bindings");
      std::error_code error; const auto resolved = fs::canonical(path, error);
      if (error || !fs::is_regular_file(path, error) || error) return failed("MSVC link input is not a readable regular file");
      if (const auto existing = admitted.find(resolved); existing != admitted.end())
      { if (declared.contains(path)) result.operandContents.emplace(path, existing->second); continue; }
      if (admitted.size() >= 8192 || (!declared.contains(path) && result.files.size() >= 512))
        return failed("MSVC link input file count exceeds its observation budget");
      const auto size = fs::file_size(path, error);
      if (error || size > fileBytes || size > totalBytes - consumed) return failed("MSVC link inputs exceed their 256 MiB file or 1 GiB total byte budget");
      const auto input = observe_native_tool_file(path, fingerprints, std::min(fileBytes, totalBytes - consumed));
      if (!input) return failed("cannot verify MSVC link input content");
      consumed += size;
      const auto info = inspect_native_artifact(path);
      if (const auto issue = native_artifact_target_issue(info, platform); !issue.empty()) return failed(issue);
      if (std::any_of(info.machines.begin(), info.machines.end(), [](const auto &machine) {
            return machine.format != NativeObjectFormat::coff;
          })) return failed("MSVC link operands require COFF objects or archives, not PE images or opaque bitcode");
      const auto evidence = interpret_msvc_coff_link_evidence(info.coffLinkerDirectives);
      if (!evidence.valid()) return failed(evidence.issue);
      if (evidence.addressRuntimeInference && *evidence.addressRuntimeInference != inferAddress)
        return failed("COFF sanitizer runtime inference contradicts the selected native link policy");
      if (!visit() || fingerprints.sha256_file_identity_bounded(path, *input->maximumBytes) != input->sha256 ||
          fs::canonical(path, error) != resolved || error || !observe(path))
        return failed("MSVC link input changed during directive inspection");
      admitted.emplace(resolved, input->sha256);
      result.hasPotentialExports = result.hasPotentialExports || evidence.hasExports;
      if (declared.contains(path)) result.operandContents.emplace(path, input->sha256);
      else result.files.push_back(*input);
      if (noDefaults) continue;
      for (const auto &name : evidence.defaultLibraries)
      {
        (void)findLibrary(name);
        if (!result.issue.empty()) return result;
      }
    }
    if (!visit() || !fingerprints.valid()) return failed("MSVC link input observations changed or were incomplete");
    std::string material{"native-msvc-link-inputs-v1\n"};
    for (const auto &input : result.files) material += native_tool_input_identity(input) + '\n';
    for (const auto &name : result.potentiallyMissingLibraries) material += std::to_string(name.size()) + ':' + name + '\n';
    result.identity = sha256_hex(material);
    return result;
  }
}
