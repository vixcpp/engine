#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include "FileReplacement.hpp"
#include "CompilerProbeInputs.hpp"
#include "CompilerDriverCommand.hpp"
#include "AndroidSdkLayout.hpp"
#include "CompilerTargetName.hpp"
#include "NativePlatformEnvironment.hpp"
#include "NativeLtoTools.hpp"
#include "CompilerToolQueryDirectory.hpp"
#include "MsvcCompilerProbe.hpp"
#include "MsvcNativeArguments.hpp"
#include "NativeEnvironmentValue.hpp"
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/GetOr.hpp>
#include <nlohmann/json.hpp>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <bit>
#include <charconv>
#include <climits>
#include <iterator>
#if defined(__linux__)
#include <features.h>
#endif
namespace vix::engine::native
{
  namespace fs = std::filesystem;
  NativeToolchainProbeMode native_toolchain_probe_mode(const NativeSourcePlatform &platform,
      bool linkRequired, bool disableDefaultLibraries)
  {
    const bool foreign = platform.operatingSystem && platform.operatingSystem != NativeOperatingSystem::linux_;
    const bool runtimeFree = (platform.operatingSystem == NativeOperatingSystem::wasi ||
        platform.operatingSystem == NativeOperatingSystem::macos) && disableDefaultLibraries;
    return foreign && (!linkRequired || runtimeFree) ? NativeToolchainProbeMode::compiler_only :
        NativeToolchainProbeMode::standard_library;
  }
  namespace
  {
    constexpr std::size_t identityCacheLimit = 1024 * 1024;
    std::string path_text(const fs::path &path)
    {
#ifdef _WIN32
      const auto bytes = path.u8string(); // Preserve native extended-length prefixes.
#else
      const auto bytes = path.generic_u8string();
#endif
      return {bytes.begin(), bytes.end()};
    }
    std::optional<std::string> read_identity_cache(const fs::path &path)
    {
      std::error_code error;
      const auto status = fs::symlink_status(path, error);
      if (error || !fs::is_regular_file(status)) return std::nullopt;
      std::ifstream input(path, std::ios::binary);
      if (!input) return std::nullopt;
      std::string bytes(identityCacheLimit + 1, '\0');
      input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      const auto count = input.gcount();
      if (input.bad() || count < 0 || static_cast<std::size_t>(count) > identityCacheLimit) return std::nullopt;
      bytes.resize(static_cast<std::size_t>(count)); return bytes;
    }

    bool write_text_if_changed(const fs::path &path, const std::string &text, bool &changed)
    {
      if (text.size() > identityCacheLimit) return false;
      std::error_code error;
      fs::create_directories(path.parent_path(), error);
      if (error) return false;
      const auto status = fs::symlink_status(path, error);
      if (error == std::errc::no_such_file_or_directory) error.clear();
      if (error || (fs::exists(status) && !fs::is_regular_file(status))) return false;
      if (read_identity_cache(path) == text) { changed = false; return true; }
      fs::path staging;
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = path.parent_path() / (".vix-toolchain-identity-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate, error)) { staging = candidate; break; }
        if (error) return false;
      }
      if (staging.empty()) return false;
      struct Cleanup
      {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
      } cleanup{staging};
      const auto pending = staging / "identity.json";
      std::ofstream output(pending, std::ios::binary | std::ios::trunc);
      output.write(text.data(), static_cast<std::streamsize>(text.size())); output.close();
      if (!output || !vix::engine::detail::replace_file(pending, path, error)) return false;
      changed = true; return true;
    }

  }
    NativeSourcePlatform native_source_platform_from_compiler_target(std::string_view triple)
    {
      NativeSourcePlatform result;
      if (!detail::valid_compiler_target_name(triple)) return result;
      const auto separator = triple.find('-');
      if (separator == std::string_view::npos) return result;
      const auto architecture = triple.substr(0, separator);
      result.architecture = parse_native_architecture(architecture);
      if (!result.architecture && (architecture == "i386" || architecture == "i486" || architecture == "i586"))
        result.architecture = NativeArchitecture::x86_32;
      if (!result.architecture && ((architecture.size() > 4 && architecture.starts_with("armv") && architecture[4] >= '1' && architecture[4] <= '9') ||
          (architecture.size() > 6 && architecture.starts_with("thumbv") && architecture[6] >= '1' && architecture[6] <= '9')))
        result.architecture = NativeArchitecture::arm32;
      if (!result.architecture && architecture == "amd64") result.architecture = NativeArchitecture::x86_64;
      const auto appleOperatingSystem = [](std::string_view token) {
        for (const auto prefix : {std::string_view{"darwin"}, std::string_view{"macosx"}, std::string_view{"macos"}})
        {
          if (!token.starts_with(prefix)) continue;
          auto version = token.substr(prefix.size());
          if (version.empty()) return true;
          unsigned components = 0;
          for (;;)
          {
            const auto dot = version.find('.'); const auto component = version.substr(0, dot);
            if (++components > 3 || component.empty() || !std::all_of(component.begin(), component.end(), [](char value) {
                  return value >= '0' && value <= '9'; })) break;
            if (dot == version.npos) return true;
            version.remove_prefix(dot + 1);
          }
        }
        return false;
      };
      bool conflict = false;
      for (auto offset = separator + 1; offset < triple.size();)
      {
        const auto end = triple.find('-', offset);
        const auto token = triple.substr(offset, end == std::string_view::npos ? triple.size() - offset : end - offset);
        std::optional<NativeOperatingSystem> os;
        if (token == "linux") os = NativeOperatingSystem::linux_;
        else if (token == "android" || (token.size() > 7 && token.starts_with("android") &&
            std::all_of(token.begin() + 7, token.end(), [](char value) { return value >= '0' && value <= '9'; })) ||
            (result.architecture == NativeArchitecture::arm32 && token.starts_with("androideabi") &&
             (token.size() == 11 || std::all_of(token.begin() + 11, token.end(), [](char value) { return value >= '0' && value <= '9'; })))) os = NativeOperatingSystem::android;
        else if (token == "wasi" || token == "wasip1" || token == "wasip2") os = NativeOperatingSystem::wasi;
        else if (token.starts_with("darwin") || token.starts_with("macos"))
        {
          if (appleOperatingSystem(token)) os = NativeOperatingSystem::macos;
          else conflict = true;
        }
        else if (token == "windows" || token == "win32" || token == "mingw32") os = NativeOperatingSystem::windows;
        if (os)
        {
          // Android triples also contain linux, but use a distinct OS/runtime.
          if (result.operatingSystem && *result.operatingSystem != *os &&
              !((*result.operatingSystem == NativeOperatingSystem::linux_ && *os == NativeOperatingSystem::android) ||
                (*result.operatingSystem == NativeOperatingSystem::android && *os == NativeOperatingSystem::linux_))) conflict = true;
          if (!result.operatingSystem || *os != NativeOperatingSystem::linux_) result.operatingSystem = os;
        }
        if (end == std::string_view::npos) break;
        offset = end + 1;
      }
      if (conflict) result.operatingSystem.reset();
      if (result.operatingSystem && result.architecture) result.compilerTarget = triple;
      if (result.operatingSystem == NativeOperatingSystem::android) result.androidApi = detail::android_target_api(triple);
      return result;
    }

    bool native_compiler_targets_equivalent(std::string_view declared, std::string_view observed)
    {
      const auto left = native_source_platform_from_compiler_target(declared);
      const auto right = native_source_platform_from_compiler_target(observed);
      if (!left.operatingSystem || !left.architecture || left.operatingSystem != right.operatingSystem ||
          left.architecture != right.architecture) return false;
      return detail::compiler_target_names_equivalent(declared, observed);
    }

    static bool native_data_layout_matches(const NativeToolchainIdentity &identity, const NativeSourcePlatform &platform)
    {
      if (!platform.operatingSystem || !platform.architecture) return false;
      const auto actual = native_source_platform_from_compiler_target(identity.compilerTarget);
      if (actual.operatingSystem != platform.operatingSystem || actual.architecture != platform.architecture ||
          !identity.dataLayout.valid() || identity.dataLayout.charBits != 8 ||
          identity.compilerTarget.ends_with("-gnux32") || identity.compilerTarget.ends_with("-muslx32")) return false;
      // A driver's configured triple can remain x86_64 when a wrapper adds
      // -m32. Do not use that triple to certify a different machine format.
      // Nonconventional ABIs (x32, AArch64 ILP32) need their own explicit backend
      // contract; they cannot inherit the conventional target's admission.
      std::uint32_t pointerBytes = 0;
      switch (*actual.architecture)
      {
      case NativeArchitecture::x86_32: case NativeArchitecture::arm32: case NativeArchitecture::wasm32:
        pointerBytes = 4; break;
      case NativeArchitecture::x86_64: case NativeArchitecture::aarch64:
      case NativeArchitecture::riscv64: case NativeArchitecture::wasm64:
        pointerBytes = 8; break;
      default: return false;
      }
      const auto longBytes = actual.operatingSystem == NativeOperatingSystem::windows ? std::uint32_t{4} : pointerBytes;
      if (identity.dataLayout.pointerBytes != pointerBytes || identity.dataLayout.longBytes != longBytes) return false;
      if ((*actual.architecture == NativeArchitecture::x86_32 || *actual.architecture == NativeArchitecture::x86_64 ||
          *actual.architecture == NativeArchitecture::wasm32 || *actual.architecture == NativeArchitecture::wasm64) &&
          identity.dataLayout.byteOrder != "little") return false;
      return true;
    }

    bool native_gnu_toolchain_matches(const NativeToolchainIdentity &identity, const NativeSourcePlatform &platform)
    {
      return (identity.compilerFamily == "gcc" || identity.compilerFamily == "clang") &&
          native_data_layout_matches(identity, platform);
    }

    bool native_msvc_toolchain_matches(const NativeToolchainIdentity &identity, const NativeSourcePlatform &platform)
    {
      if (identity.compilerFamily != "msvc" || platform.operatingSystem != NativeOperatingSystem::windows ||
          (platform.architecture != NativeArchitecture::x86_32 && platform.architecture != NativeArchitecture::x86_64 &&
           platform.architecture != NativeArchitecture::aarch64) || identity.dataLayout.byteOrder != "little") return false;
      const auto separator = identity.compilerTarget.rfind('-');
      if (separator == std::string::npos) return false;
      const auto abi = std::string_view{identity.compilerTarget}.substr(separator + 1);
      if (!abi.starts_with("msvc")) return false;
      auto version = abi.substr(4);
      if (!version.empty())
      {
        bool digit = false;
        for (const char value : version)
          if (value >= '0' && value <= '9') digit = true;
          else if (value == '.' && digit) digit = false;
          else return false;
        if (!digit) return false;
      }
      return native_data_layout_matches(identity, platform);
    }

    bool native_toolchain_matches(const NativeToolchainIdentity &identity, const NativeSourcePlatform &platform)
    {
      return identity.compilerFamily == "msvc" ? native_msvc_toolchain_matches(identity, platform) :
          native_gnu_toolchain_matches(identity, platform);
    }

    std::string native_toolchain_instrumentation_issue(const NativeToolchainIdentity &identity, SanitizerMode mode)
    {
      const auto platform = native_source_platform_from_compiler_target(identity.compilerTarget);
      if (platform.operatingSystem == NativeOperatingSystem::windows && mode != SanitizerMode::None)
      {
        if (identity.compilerFamily != "msvc" || mode != SanitizerMode::Address ||
            (platform.architecture != NativeArchitecture::x86_32 && platform.architecture != NativeArchitecture::x86_64))
          return "selected Windows compiler and architecture do not provide the requested sanitizer contract";
        // Compiler command support is checked by actual compilation. Final
        // links additionally retain the finite installed ASan runtime closure.
        return {};
      }
      if (mode == SanitizerMode::None || platform.operatingSystem != NativeOperatingSystem::android) return {};
      const auto sdk = detail::android_sdk_layout(identity.compilerTarget);
      if (identity.compilerFamily != "clang" || !sdk || !identity.observedSysroot || identity.observedSysroot->empty() ||
          !identity.resolvedSysroot || identity.resolvedSysroot->empty())
        return "Android sanitizer instrumentation requires observed Clang and NDK API/sysroot facts";
      if (mode == SanitizerMode::Thread && sdk->api < 24)
        return "Android ThreadSanitizer requires API 24 or newer; the target runtime uses libc symbols unavailable at earlier API levels";
      return {};
    }

    bool native_linux_toolchain_matches(const NativeToolchainIdentity &identity, const NativeSourcePlatform &platform)
    { return platform.operatingSystem == NativeOperatingSystem::linux_ && native_gnu_toolchain_matches(identity, platform); }

    bool NativeDataLayout::valid() const noexcept
    {
      const auto width = [](std::uint32_t value) { return value != 0 && value <= 32 && (value & (value - 1)) == 0; };
      return width(pointerBytes) && width(longBytes) && width(charBits) &&
          (byteOrder == "little" || byteOrder == "big") &&
          (armCallingConvention == "unknown" || armCallingConvention == "aapcs" || armCallingConvention == "aapcs-vfp");
    }

    std::string NativeDataLayout::identity() const
    {
      return "native-data-layout-v1:" + std::to_string(pointerBytes) + ":" + std::to_string(longBytes) +
          ":" + std::to_string(charBits) + ":" + byteOrder + ":" + armCallingConvention;
    }

    bool native_host_toolchain_compatible(const NativeToolchainIdentity &identity)
    {
      const auto host = native_source_platform_from_identity(native_platform_identity());
      if (host.operatingSystem != NativeOperatingSystem::linux_ && host.operatingSystem != NativeOperatingSystem::macos &&
          host.operatingSystem != NativeOperatingSystem::windows) return false;
      const auto &layout = identity.dataLayout;
      const auto hostOrder = std::endian::native == std::endian::little ? "little" :
          std::endian::native == std::endian::big ? "big" : "unknown";
      if (!(host.operatingSystem == NativeOperatingSystem::windows ? native_msvc_toolchain_matches(identity, host) :
            native_gnu_toolchain_matches(identity, host)) ||
          identity.compilerTarget.find("gnux32") != std::string::npos || !layout.valid() ||
          layout.pointerBytes != sizeof(void *) || layout.longBytes != sizeof(long) || layout.charBits != CHAR_BIT || layout.byteOrder != hostOrder)
        return false;
#if defined(__arm__) || defined(_M_ARM)
#if defined(__ARM_PCS_VFP)
      return layout.armCallingConvention == "aapcs-vfp";
#elif defined(__ARM_PCS)
      return layout.armCallingConvention == "aapcs";
#else
      return false;
#endif
#else
      return true;
#endif
    }

    bool native_linux_host_toolchain_compatible(const NativeToolchainIdentity &identity)
    {
      return native_host_source_platform().operatingSystem == NativeOperatingSystem::linux_ &&
          native_host_toolchain_compatible(identity);
    }


#ifndef _WIN32
    static std::optional<std::string_view> macro_value(std::string_view text, std::string_view name)
    {
      const std::string prefix = "#define " + std::string{name} + " ";
      std::optional<std::string_view> found;
      for (std::size_t offset = 0; offset < text.size();)
      {
        const auto end = text.find('\n', offset);
        auto line = text.substr(offset, end == std::string_view::npos ? text.size() - offset : end - offset);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with(prefix))
        {
          const auto value = line.substr(prefix.size());
          if (found && *found != value) return std::nullopt;
          found = value;
        }
        if (end == std::string_view::npos) break;
        offset = end + 1;
      }
      return found;
    }

    static std::optional<std::string> compiler_predefines_identity(std::string_view text)
    {
      // Reuse the bounded -dM evidence already collected by the metadata probe.
      // Keep macro definitions and their continuations in reported order;
      // wrapper progress messages and verbose tool paths are not macro inputs.
      if (text.size() > 1024 * 1024) return std::nullopt;
      std::string material{"native-compiler-predefines-v1\n"};
      bool found = false, continuation = false;
      for (std::size_t offset = 0; offset < text.size();)
      {
        const auto end = text.find('\n', offset);
        auto line = text.substr(offset, end == std::string_view::npos ? text.size() - offset : end - offset);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (continuation || line.starts_with("#define "))
        {
          found = true;
          material += std::to_string(line.size()) + ":";
          material.append(line); material.push_back('\n');
          continuation = !line.empty() && line.back() == '\\';
        }
        if (end == std::string_view::npos) break;
        offset = end + 1;
      }
      if (!found || continuation) return std::nullopt;
      return sha256_hex(material);
    }

    static NativeDataLayout compiler_data_layout(std::string_view text)
    {
      NativeDataLayout layout;
      const auto number = [&](std::string_view name) -> std::uint32_t {
        const auto value = macro_value(text, name);
        if (!value) return 0;
        std::uint32_t parsed = 0;
        const auto result = std::from_chars(value->data(), value->data() + value->size(), parsed);
        return result.ec == std::errc{} && result.ptr == value->data() + value->size() ? parsed : 0;
      };
      layout.pointerBytes = number("__SIZEOF_POINTER__");
      layout.longBytes = number("__SIZEOF_LONG__");
      layout.charBits = number("__CHAR_BIT__");
      const auto order = macro_value(text, "__BYTE_ORDER__");
      if (order)
      {
        if (*order == "__ORDER_LITTLE_ENDIAN__" || (macro_value(text, "__ORDER_LITTLE_ENDIAN__") &&
            order == macro_value(text, "__ORDER_LITTLE_ENDIAN__"))) layout.byteOrder = "little";
        else if (*order == "__ORDER_BIG_ENDIAN__" || (macro_value(text, "__ORDER_BIG_ENDIAN__") &&
            order == macro_value(text, "__ORDER_BIG_ENDIAN__"))) layout.byteOrder = "big";
      }
      if (number("__ARM_PCS_VFP") == 1) layout.armCallingConvention = "aapcs-vfp";
      else if (number("__ARM_PCS") == 1) layout.armCallingConvention = "aapcs";
      return layout;
    }

    static std::string first_token_after(std::string_view text, std::string_view marker)
    {
      const auto position = text.find(marker);
      if (position == std::string_view::npos) return {};
      auto begin = position + marker.size();
      while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
      auto end = begin;
      while (end < text.size() && text[end] != ' ' && text[end] != '\t' &&
             text[end] != '\r' && text[end] != '\n' && text[end] != ')') ++end;
      return std::string{text.substr(begin, end - begin)};
    }

#endif

    NativeToolchainIdentity native_toolchain_identity(const fs::path &projectRoot,
        std::string_view selectedCompiler, const process::ObservationOptions *observation,
        NativeLanguage language, const NativeToolchainEnvironment *environment,
        const fs::path &stateDirectory, InputFingerprintSession *fingerprints, NativeToolchainProbeMode mode, const fs::path &sysroot)
    {
      const std::string configured = selectedCompiler.empty()
          ? native_environment_value(environment, language == NativeLanguage::c ? "CC" : "CXX").value_or("") : std::string{selectedCompiler};
#ifdef _WIN32
      const std::string command = configured.empty() ? "cl" : configured;
#else
      const std::string command = configured.empty() ? (language == NativeLanguage::c ? "cc" : "c++") : configured;
#endif
      std::error_code ec;
      NativeToolchainIdentity identity;
      const auto workingRoot = fs::absolute(projectRoot.empty() ? fs::path{"."} : projectRoot, ec);
      if (ec) { identity.compilerFamily = "unknown"; return identity; }
      if (!sysroot.empty())
      {
#ifdef _WIN32
        identity.compilerFamily = "unknown"; return identity;
#endif
        if (sysroot.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
        { identity.compilerFamily = "unknown"; return identity; }
        identity.sysroot = normalize_dependency_path(sysroot.is_absolute() ? sysroot : workingRoot / sysroot);
        if (identity.sysroot.native().size() > detail::CompilerProbeInputs::pathLimit || !fs::is_directory(identity.sysroot, ec) || ec)
        { identity.compilerFamily = "unknown"; return identity; }
      }
      InputFingerprintSession ownedInputs;
      auto &inputs = fingerprints ? *fingerprints : ownedInputs;
      detail::CompilerProbeInputs probeInputs;
      const auto resolved = selectedCompiler.empty()
          ? resolve_native_environment_tool(language == NativeLanguage::c ? "CC" : "CXX", detail::native_environment_path(command), projectRoot, environment)
          : resolve_native_executable(detail::native_environment_path(command), projectRoot, environment);
      if (resolved)
        identity.compilerPath = path_text(*resolved);
      if (identity.compilerPath.empty())
        identity.compilerPath = "unresolved-sha256:" + sha256_hex(command);

      bool scriptCompiler = false;
      if (!identity.compilerPath.starts_with("unresolved-sha256:"))
      {
        const auto executable = detail::native_environment_path(identity.compilerPath);
        std::ifstream compilerInput(executable, std::ios::binary);
        char magic[2]{};
        if (compilerInput.read(magic, sizeof(magic)))
          scriptCompiler = magic[0] == '#' && magic[1] == '!';
        ec.clear();
        const auto size = fs::file_size(executable, ec);
        if (!ec)
        {
          const auto modified = fs::last_write_time(executable, ec);
          if (!ec)
          {
            identity.executableSize = size;
            identity.executableMtimeTicks = static_cast<std::int64_t>(modified.time_since_epoch().count());
            identity.executableStatAvailable = true;
          }
        }
      }

      std::optional<std::string> compilerObservation;
      if (!identity.compilerPath.starts_with("unresolved-sha256:"))
      {
        compilerObservation = inputs.file_observation_identity(detail::native_environment_path(identity.compilerPath));
        const auto canonicalCompiler = fs::canonical(detail::native_environment_path(identity.compilerPath), ec);
        const auto content = ec ? std::optional<std::string>{} : inputs.file_content_identity(canonicalCompiler);
        if (!content || !inputs.valid())
        { identity.compilerFamily = "unknown"; return identity; }
        identity.executableContentIdentity = *content;
      }

      if (mode != NativeToolchainProbeMode::standard_library && mode != NativeToolchainProbeMode::compiler_only)
      { identity.compilerFamily = "unknown"; return identity; }
      auto identityCache = native_toolchain_identity_cache_path(stateDirectory.empty() ? projectRoot : stateDirectory);
#ifdef _WIN32
      identityCache += ".msvc-probe-v1";
#endif
      if (mode == NativeToolchainProbeMode::compiler_only) identityCache += ".compiler-only";
      if (language == NativeLanguage::c) identityCache += ".c";
      if (!identity.sysroot.empty()) identityCache += ".sysroot-" + sha256_hex(path_text(identity.sysroot));
      if (environment)
      {
        if (!environment->issue().empty()) { identity.compilerFamily = "unknown"; return identity; }
        identityCache += ".env-" + environment->identity();
      }
      // Include inherited search configuration too. A closed environment is
      // already bounded/validated; inherited values are hashed, never logged.
      // Re-observe facts cached under older evidence parsing assumptions.
      std::string probeEnvironment{detail::compiler_include_search_schema};
      probeEnvironment += detail::CompilerProbeInputs::captureSchema;
      probeEnvironment.push_back('\n');
      const auto physicalWorkingRoot = fs::canonical(workingRoot, ec);
      if (ec) { identity.compilerFamily = "unknown"; return identity; }
      // Alias bindings are transient execution prerequisites, not portable
      // search namespaces. Retain their native epochs through observation
      // without tying future source relocation to unrelated parent contents.
      std::map<std::pair<fs::path, bool>, std::string> workingBindings;
      const auto retainWorking = [&](const fs::path &path, bool follow) {
        const auto observed = inputs.file_observation_identity(path, follow);
        if (!observed) return false;
        const auto [old, inserted] = workingBindings.emplace(std::pair{path, follow}, *observed);
        return inserted || old->second == *observed;
      };
      std::size_t workingVisits = 0;
      std::string workingIssue;
      if (!retainWorking(physicalWorkingRoot, true) || !detail::observe_native_path_bindings(workingRoot,
          [&](const fs::path &path, bool follow) { return follow || retainWorking(path, false); },
          [&] { return ++workingVisits <= 4096; }, workingIssue))
      { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = "cannot observe native compiler working-directory bindings"; return identity; }
      if (fs::canonical(workingRoot, ec) != physicalWorkingRoot || ec)
      { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = "native compiler working directory changed during observation"; return identity; }
      const auto physicalWorkingText = path_text(physicalWorkingRoot);
      probeEnvironment += "physical-working-directory:" + std::to_string(physicalWorkingText.size()) + ':' + physicalWorkingText + '\n';
      for (const auto *name : {"PATH", "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "OBJC_INCLUDE_PATH",
          "GCC_EXEC_PREFIX", "COMPILER_PATH", "SDKROOT", "MACOSX_DEPLOYMENT_TARGET"})
      {
        const auto value = native_environment_value(environment, name);
        probeEnvironment += std::string{name} + ':' + (value ? std::to_string(value->size()) + ':' + *value : "absent") + '\n';
      }
      // The reported target is not known until this probe. Include platform
      // selectors in probe reuse without guessing them from the executable
      // name. Artifact contexts below use the actual selected target's inputs.
      const auto appendProbeEnvironment = [&](std::string_view name) {
        const auto value = native_environment_value(environment, name);
        probeEnvironment += std::string{name} + ':' + (value ? std::to_string(value->size()) + ':' + *value : "absent") + '\n';
      };
      for (const auto name : detail::apple_tool_environment)
        if (name != "SDKROOT" && name != "MACOSX_DEPLOYMENT_TARGET") appendProbeEnvironment(name);
      for (const auto name : detail::windows_tool_environment) appendProbeEnvironment(name);
      detail::NativeLtoTools compilerPrograms;
#ifdef _WIN32
      probeEnvironment += "msvc-probe-source:" + sha256_hex(detail::msvc_compiler_probe_source(language, mode)) + '\n';
      if (!identity.compilerPath.starts_with("unresolved-sha256:"))
      {
        // Keep declared driver options distinct from compiler-reported macro
        // facts. Consumers of the identity must not lose an unused probe macro
        // which still changes compilation of their own sources.
        std::string compilationEnvironment{"native-msvc-compilation-environment-v1;"};
        for (const auto *name : {"CL", "_CL_"})
        {
          compilationEnvironment += std::string{name} + ':';
          const auto value = native_environment_value(environment, name).value_or("");
          const auto arguments = detail::resolve_msvc_environment_arguments(value, workingRoot);
          if (!arguments.issue.empty())
          { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = std::string{name} + ": " + arguments.issue; return identity; }
          for (const auto &argument : arguments.arguments)
            compilationEnvironment += std::to_string(argument.size()) + ':' + argument;
          compilationEnvironment += ';';
        }
        const auto includes = native_environment_value(environment, "INCLUDE").value_or("");
        compilationEnvironment += "INCLUDE:" + std::to_string(includes.size()) + ':' + includes;
        identity.buildEnvironmentIdentity = sha256_hex(compilationEnvironment);
        const auto access = inputs.namespace_access_identity();
        if (!access) { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = "MSVC requires reliable primary-token access observations"; return identity; }
        probeEnvironment += "access:" + *access + '\n';
        compilerPrograms = detail::observe_msvc_compiler_programs(detail::native_environment_path(identity.compilerPath), inputs, language);
        if (!compilerPrograms.valid()) { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = compilerPrograms.issue; return identity; }
        identity.compilerProgramsIdentity = compilerPrograms.identity;
        probeEnvironment += "compiler-programs-v1:" + compilerPrograms.identity + '\n';
      }
#else
      compilerPrograms = detail::observe_native_driver_tools(identity.compilerPath, language, workingRoot, {}, false, false,
          {}, {}, observation, &inputs, environment, identity.sysroot, NativeArtifactKind::preprocessed);
      if (!compilerPrograms.valid()) { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = compilerPrograms.issue; return identity; }
      identity.compilerProgramsIdentity = compilerPrograms.identity;
      probeEnvironment += "compiler-programs-v1:" + compilerPrograms.identity + '\n';
#endif
      const auto probeEnvironmentIdentity = sha256_hex(probeEnvironment);
      // A script may select its real compiler or flags from the environment
      // without changing its own file. Reprobe it before using SDK ABI data.
      if (identity.executableStatAvailable && !scriptCompiler && identity.sysroot.empty())
      {
        std::error_code cacheError;
        if (fs::is_regular_file(identityCache, cacheError) && !cacheError)
        {
          const auto input = read_identity_cache(identityCache);
          try
          {
            const auto cached = input ? nlohmann::json::parse(*input, nullptr, false, true) : nlohmann::json{};
            if (cached.is_object() && !cached.is_discarded() &&
                cached.value("schema", std::string{}) == "native-toolchain-identity-v8" &&
                cached.value("probe_environment", std::string{}) == probeEnvironmentIdentity &&
                cached.value("working_directory", std::string{}) == path_text(workingRoot) &&
                cached.value("compiler_path", std::string{}) == identity.compilerPath &&
                cached.value("executable_size", std::uintmax_t{}) == identity.executableSize &&
                cached.value("executable_mtime_ticks", std::int64_t{}) == identity.executableMtimeTicks &&
                cached.value("executable_content_identity", std::string{}) == identity.executableContentIdentity &&
                cached.contains("compiler_family") && cached.at("compiler_family").is_string() &&
                cached.contains("compiler_version") && cached.at("compiler_version").is_string() &&
                cached.contains("compiler_target") && cached.at("compiler_target").is_string() &&
                cached.contains("cxx_standard_library") && cached.at("cxx_standard_library").is_string() &&
                cached.contains("libstdcxx_abi") && cached.at("libstdcxx_abi").is_string() &&
                cached.contains("data_layout") && cached.at("data_layout").is_object() &&
                cached.contains("predefined_macros_identity") && cached.at("predefined_macros_identity").is_string())
            {
              const auto &layout = cached.at("data_layout");
              const auto width = [&](const char *name) -> std::uint32_t {
                const auto &value = layout.at(name);
                return value.is_number_unsigned() && value.get<std::uint64_t>() <= 32 ? value.get<std::uint32_t>() : 0;
              };
              NativeDataLayout facts{width("pointer_bytes"), width("long_bytes"), width("char_bits"),
                  layout.at("byte_order").get<std::string>(), layout.at("arm_calling_convention").get<std::string>()};
              const auto readInputs = [&](const char *field, auto &destination, std::size_t limit, bool content) {
                if (!cached.contains(field) || !cached.at(field).is_object() || cached.at(field).size() > limit) return false;
                for (auto item = cached.at(field).begin(); item != cached.at(field).end(); ++item)
                {
                  if (item.key().size() > detail::CompilerProbeInputs::pathLimit || item.key().find('\0') != std::string::npos ||
                      !item.value().is_string()) return false;
                  const auto value = item.value().get<std::string>();
                  if (value.empty() || value.size() > 4096 || (content && (value.size() != 64 ||
                      !std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })))) return false;
                  const fs::path path{std::u8string{item.key().begin(), item.key().end()}};
                  if (!path.is_absolute() || !destination.emplace(path, value).second) return false;
                }
                return true;
              };
              const bool inputRecord = readInputs("probe_inputs", probeInputs.files, detail::CompilerProbeInputs::fileLimit, true) &&
                  readInputs("probe_observations", probeInputs.observations, detail::CompilerProbeInputs::observationLimit, false) &&
                  (mode == NativeToolchainProbeMode::compiler_only || (!probeInputs.files.empty() && !probeInputs.observations.empty()));
              const auto readRoot = [&](const char *field, std::optional<fs::path> &destination) {
                if (!cached.contains(field)) return false;
                const auto &value = cached.at(field);
                if (value.is_null()) return true;
                if (!value.is_string()) return false;
                const auto text = value.get<std::string>();
                if (text.empty() || text.size() > detail::CompilerProbeInputs::pathLimit || text.find('\0') != std::string::npos) return false;
                fs::path path{std::u8string{text.begin(), text.end()}};
                if (!path.is_absolute()) return false;
                destination = std::move(path); return true;
              };
              std::optional<fs::path> observedRoot, resolvedRoot;
              bool validRoots = readRoot("observed_sysroot", observedRoot) && readRoot("resolved_sysroot", resolvedRoot) &&
                  observedRoot.has_value() == resolvedRoot.has_value();
              if (mode == NativeToolchainProbeMode::standard_library &&
                  native_source_platform_from_compiler_target(cached.value("compiler_target", std::string{})).operatingSystem == NativeOperatingSystem::android && !observedRoot)
                validRoots = false;
              if (validRoots && observedRoot)
              {
                std::error_code bindingError;
                validRoots = fs::canonical(*observedRoot, bindingError) == *resolvedRoot && !bindingError &&
                    probeInputs.observations.contains(*resolvedRoot);
              }
              const auto macros = cached.at("predefined_macros_identity").get<std::string>();
              const bool validMacros = macros.size() == 64 && std::all_of(macros.begin(), macros.end(),
                  [](char value) { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); });
              if (facts.valid() && validMacros && validRoots && inputRecord && probeInputs.matches(inputs))
              {
                identity.dataLayout = std::move(facts);
                identity.compilerFamily = cached.at("compiler_family").get<std::string>();
                identity.compilerVersion = cached.at("compiler_version").get<std::string>();
                identity.compilerTarget = cached.at("compiler_target").get<std::string>();
                identity.cxxStandardLibrary = cached.at("cxx_standard_library").get<std::string>();
                identity.libstdcxxAbi = cached.at("libstdcxx_abi").get<std::string>();
                identity.predefinedMacrosIdentity = macros;
                identity.observedSysroot = std::move(observedRoot); identity.resolvedSysroot = std::move(resolvedRoot);
              }
            }
          }
          catch (const nlohmann::json::exception &) {}
        }
      }

#ifndef _WIN32
      if (identity.compilerFamily.empty() &&
          !identity.compilerPath.starts_with("unresolved-sha256:"))
      {
        probeInputs = {};
        // Verbose preprocessing supplies compiler and standard-library facts,
        // including flags inserted by a fixed compiler wrapper.
        vix::engine::process::Command probe;
        probe.mergeStdErr = false;
        detail::CompilerToolQueryDirectory temporary;
        if (temporary.path.empty()) { identity.compilerFamily = "unknown"; return identity; }
        const auto dependencyReport = temporary.path / "probe.d";
        probe.argv = {identity.compilerPath, "-v", "-dM"};
        if (!identity.sysroot.empty()) probe.argv.push_back("--sysroot=" + path_text(identity.sysroot));
        if (mode == NativeToolchainProbeMode::standard_library)
          probe.argv.insert(probe.argv.end(), {"-MD", "-MF", path_text(dependencyReport), "-MT", "vix-toolchain-probe",
              "-include", language == NativeLanguage::c ? "stddef.h" : "string"});
        probe.argv.insert(probe.argv.end(), {"-E", "-x", language == NativeLanguage::c ? "c" : "c++", "-"});
        probe.workingDirectory = workingRoot;
        probe.environment.emplace_back("LC_ALL", "C");
        if (environment) environment->apply(probe);
        // Probing owns an empty source stream. Never inherit a terminal or a
        // caller's program input, and retire descendants before accepting facts.
        auto options = observation ? *observation : process::ObservationOptions{};
        options.standardInput = std::string_view{};
        options.inheritOutput = false; options.sink = {};
        options.ownProcessGroup = true;
        options.retireDescendantsOnExit = true;
        options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
        if (options.timeout == std::chrono::milliseconds::zero() || options.timeout > std::chrono::seconds{15})
          options.timeout = std::chrono::seconds{15};
        const auto deadline = std::chrono::steady_clock::now() + options.timeout;
        auto observed = process::observe(probe, options);
        const auto complete = [](const process::Observation &value) {
          return value.started && value.exitCode == 0 && value.evidenceComplete && value.captureComplete &&
              value.inputComplete && !value.interrupted && !value.timedOut;
        };
        const auto reportedTarget = first_token_after(observed.stdoutEvidence + observed.stderrEvidence, "Target: ");
        const auto preprocessorRoot = complete(observed) ? vix::engine::detail::compiler_driver_sysroot(observed.stderrEvidence) : std::nullopt;
        const bool queryLinkRoot = !preprocessorRoot && identity.sysroot.empty() &&
            native_source_platform_from_compiler_target(reportedTarget).operatingSystem == NativeOperatingSystem::android;
        // Android Clang may express its implicit SDK only in the printed link
        // command, while its preprocessor uses SDK include directories directly.
        // Observe that command as data with exclusively owned dummy paths.
        const auto linkRoot = [&]() -> std::optional<fs::path> {
          const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
          if (remaining <= std::chrono::milliseconds::zero()) return std::nullopt;
          const auto dummy = temporary.path / "sdk-probe.o", output = temporary.path / "sdk-probe-output";
          { std::ofstream input(dummy, std::ios::binary); if (!input) return std::nullopt; }
          process::Command query; query.argv = {identity.compilerPath, "-###", path_text(dummy), "-o", path_text(output)};
          query.workingDirectory = workingRoot; query.mergeStdErr = false; query.environment = probe.environment; query.inheritEnvironment = probe.inheritEnvironment;
          auto queryOptions = options; queryOptions.timeout = remaining;
          const auto result = process::observe(query, queryOptions);
          const auto selected = complete(result) ? vix::engine::detail::compiler_driver_output_command(result.stdoutEvidence + result.stderrEvidence, output) : std::nullopt;
          if (!selected) return std::nullopt;
          if (const auto root = vix::engine::detail::compiler_command_sysroot(*selected)) return root;
          const auto layout = detail::android_sdk_layout(reportedTarget);
          return layout ? detail::android_sdk_root_from_link_command(*selected, *layout) : std::nullopt;
        };
        const auto reportedRoot = queryLinkRoot ? linkRoot() : preprocessorRoot;
        if (queryLinkRoot && !reportedRoot && mode == NativeToolchainProbeMode::standard_library)
        { identity.compilerFamily = "unknown"; return identity; }
        if (reportedRoot)
        {
          const auto logical = normalize_dependency_path(reportedRoot->is_absolute() ? *reportedRoot : workingRoot / *reportedRoot);
          const auto actual = fs::canonical(logical, ec);
          if (ec || !fs::is_directory(actual, ec) || ec) { identity.compilerFamily = "unknown"; return identity; }
          if (!identity.sysroot.empty() && fs::canonical(identity.sysroot, ec) != actual)
          { identity.compilerFamily = "unknown"; return identity; }
          if (ec) { identity.compilerFamily = "unknown"; return identity; }
          identity.observedSysroot = logical; identity.resolvedSysroot = actual;
        }
        else if (!identity.sysroot.empty()) { identity.compilerFamily = "unknown"; return identity; }
        const bool sdkSettings = native_source_platform_from_compiler_target(reportedTarget).operatingSystem == NativeOperatingSystem::macos;
        const auto sdkRoot = identity.observedSysroot.value_or(fs::path{});
        if (complete(observed) && (mode == NativeToolchainProbeMode::standard_library || identity.observedSysroot))
        {
          // The discovery run names the finite inputs. The second run binds
          // facts to observations acquired before and after actual consumption.
          probeInputs = {};
          InputFingerprintSession before;
          if ((mode == NativeToolchainProbeMode::standard_library && !probeInputs.capture(dependencyReport, observed.stderrEvidence, workingRoot, before)) ||
              !probeInputs.capture_sysroot(sdkRoot, before, sdkSettings))
          { identity.compilerFamily = "unknown"; return identity; }
          const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
          if (remaining <= std::chrono::milliseconds::zero())
          { identity.compilerFamily = "unknown"; return identity; }
          options.timeout = remaining;
          const auto verified = process::observe(probe, options);
          detail::CompilerProbeInputs afterInputs;
          InputFingerprintSession after;
          const auto verifiedRoot = queryLinkRoot ? linkRoot() : vix::engine::detail::compiler_driver_sysroot(verified.stderrEvidence);
          if (!complete(verified) || verifiedRoot != reportedRoot ||
              first_token_after(verified.stdoutEvidence + verified.stderrEvidence, "Target: ") != reportedTarget || !probeInputs.matches(after) ||
              (mode == NativeToolchainProbeMode::standard_library && !afterInputs.capture(dependencyReport, verified.stderrEvidence, workingRoot, after)) ||
              !afterInputs.capture_sysroot(sdkRoot, after, sdkSettings) ||
              afterInputs.files != probeInputs.files || afterInputs.observations != probeInputs.observations ||
              verified.stdoutEvidence != observed.stdoutEvidence)
          { identity.compilerFamily = "unknown"; return identity; }
          observed = verified;
        }
        process::Result result;
        result.started = observed.started && observed.evidenceComplete && observed.captureComplete &&
            observed.inputComplete && !observed.interrupted && !observed.timedOut;
        result.exitCode = observed.exitCode;
        result.output = observed.stdoutEvidence + observed.stderrEvidence;
        if (result.success())
        {
          const auto predefines = compiler_predefines_identity(observed.stdoutEvidence);
          if (!predefines) { identity.compilerFamily = "unknown"; return identity; }
          identity.predefinedMacrosIdentity = *predefines;
          const std::string_view output{result.output};
          identity.dataLayout = compiler_data_layout(output);
          if (output.find("clang version ") != std::string_view::npos)
          {
            identity.compilerFamily = "clang";
            identity.compilerVersion = first_token_after(output, "clang version ");
          }
          else if (output.find("gcc version ") != std::string_view::npos ||
                   output.find("g++ version ") != std::string_view::npos)
          {
            identity.compilerFamily = "gcc";
            const auto marker = output.find("gcc version ") != std::string_view::npos
                                  ? std::string_view{"gcc version "}
                                  : std::string_view{"g++ version "};
            identity.compilerVersion = first_token_after(output, marker);
          }
          const auto targetMarker = output.find("Target: ");
          if (targetMarker != std::string_view::npos)
            identity.compilerTarget = first_token_after(output, "Target: ");
          if (output.find("#define __GLIBCXX__ ") != std::string_view::npos)
          {
            identity.cxxStandardLibrary = "libstdc++";
            identity.libstdcxxAbi =
                first_token_after(output, "#define _GLIBCXX_USE_CXX11_ABI ");
          }
          else if (output.find("#define _LIBCPP_VERSION ") != std::string_view::npos)
            identity.cxxStandardLibrary = "libc++";
        }
      }
#else
      if (identity.compilerFamily.empty() && !identity.compilerPath.starts_with("unresolved-sha256:"))
      {
        const auto facts = detail::observe_msvc_compiler_facts(identity.compilerPath, workingRoot, language, mode, observation,
            environment, probeInputs, identity.compilerProgramsIssue);
        if (!facts) { identity.compilerFamily = "unknown"; return identity; }
        identity.compilerFamily = "msvc"; identity.compilerVersion = facts->version; identity.compilerTarget = facts->target;
        identity.cxxStandardLibrary = facts->standardLibrary; identity.dataLayout = facts->layout;
        identity.predefinedMacrosIdentity = sha256_hex(facts->material + detail::msvc_compiler_probe_source(language, mode));
      }
#endif
      if (!identity.executableContentIdentity.empty())
      {
        InputFingerprintSession current;
        const bool unchanged = compilerObservation
            ? current.file_observation_identity(detail::native_environment_path(identity.compilerPath)) == compilerObservation
            : current.file_content_identity(detail::native_environment_path(identity.compilerPath)) == identity.executableContentIdentity;
        if (!unchanged)
        {
          identity.compilerFamily = "unknown"; identity.compilerVersion = "unknown";
          identity.compilerTarget = "unknown"; identity.cxxStandardLibrary = "unknown";
          identity.libstdcxxAbi = "unknown"; identity.dataLayout = {}; identity.executableContentIdentity.clear();
          identity.predefinedMacrosIdentity.clear();
          return identity;
        }
      }
      if (identity.compilerFamily.empty()) identity.compilerFamily = "unknown";
      if (identity.compilerFamily != "unknown")
      {
        identity.probeInputHashes = probeInputs.files;
        identity.probeObservations = probeInputs.observations;
        for (const auto &[path, expected] : compilerPrograms.observations)
        {
          const auto [previous, inserted] = identity.probeObservations.emplace(path, expected);
          if ((!inserted && previous->second != expected) || identity.probeObservations.size() > detail::CompilerProbeInputs::observationLimit)
          { identity.compilerFamily = "unknown"; return identity; }
        }
        InputFingerprintSession finalPrograms;
        for (const auto &[path, expected] : compilerPrograms.observations)
          if (finalPrograms.file_observation_identity(path, !vix::engine::detail::is_native_file_binding_identity(expected)) != expected)
          { identity.compilerFamily = "unknown"; return identity; }
        if (!compilerPrograms.inputs.empty())
        {
          const auto verified = identity.compilerFamily == "msvc"
              ? detail::observe_msvc_compiler_programs(detail::native_environment_path(identity.compilerPath), inputs, language)
              : detail::observe_native_driver_tools(identity.compilerPath, language, workingRoot, {}, false, false,
                  {}, {}, observation, &inputs, environment, identity.sysroot, NativeArtifactKind::preprocessed);
          if (!verified.valid() || verified.identity != compilerPrograms.identity)
          { identity.compilerFamily = "unknown"; return identity; }
          for (const auto &[path, expected] : compilerPrograms.observations)
            if (finalPrograms.file_observation_identity(path, !vix::engine::detail::is_native_file_binding_identity(expected)) != expected)
            { identity.compilerFamily = "unknown"; return identity; }
        }
      }
      if (identity.compilerVersion.empty()) identity.compilerVersion = "unknown";
      if (identity.compilerTarget.empty()) identity.compilerTarget = "unknown";
      if (mode == NativeToolchainProbeMode::compiler_only)
      { identity.cxxStandardLibrary = "unknown"; identity.libstdcxxAbi = "unknown"; }
      if (identity.cxxStandardLibrary.empty()) identity.cxxStandardLibrary = "unknown";
      if (identity.libstdcxxAbi != "0" && identity.libstdcxxAbi != "1")
        identity.libstdcxxAbi = "unknown";
      for (const auto &[binding, expected] : workingBindings)
        if (inputs.file_observation_identity(binding.first, binding.second) != expected)
        { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = "native compiler working-directory binding changed during observation"; return identity; }
      if (fs::canonical(workingRoot, ec) != physicalWorkingRoot || ec)
      { identity.compilerFamily = "unknown"; identity.compilerProgramsIssue = "native compiler working directory changed during observation"; return identity; }
      if (identity.executableStatAvailable && identity.compilerFamily != "unknown" &&
          identity.compilerTarget != "unknown" && identity.dataLayout.valid())
      {
        try
        {
          nlohmann::json cached{
            {"schema", "native-toolchain-identity-v8"},
            {"probe_environment", probeEnvironmentIdentity},
            {"working_directory", path_text(workingRoot)},
            {"declared_sysroot", path_text(identity.sysroot)},
            {"observed_sysroot", identity.observedSysroot ? nlohmann::json(path_text(*identity.observedSysroot)) : nlohmann::json(nullptr)},
            {"resolved_sysroot", identity.resolvedSysroot ? nlohmann::json(path_text(*identity.resolvedSysroot)) : nlohmann::json(nullptr)},
            {"compiler_path", identity.compilerPath},
            {"executable_size", identity.executableSize},
            {"executable_mtime_ticks", identity.executableMtimeTicks},
            {"executable_content_identity", identity.executableContentIdentity},
            {"compiler_family", identity.compilerFamily},
            {"compiler_version", identity.compilerVersion},
            {"compiler_target", identity.compilerTarget},
            {"cxx_standard_library", identity.cxxStandardLibrary},
            {"libstdcxx_abi", identity.libstdcxxAbi},
            {"predefined_macros_identity", identity.predefinedMacrosIdentity},
            {"data_layout", {{"pointer_bytes", identity.dataLayout.pointerBytes}, {"long_bytes", identity.dataLayout.longBytes},
              {"char_bits", identity.dataLayout.charBits}, {"byte_order", identity.dataLayout.byteOrder},
              {"arm_calling_convention", identity.dataLayout.armCallingConvention}}}};
          cached["probe_inputs"] = nlohmann::json::object();
          for (const auto &[path, hash] : probeInputs.files) cached["probe_inputs"][path_text(path)] = hash;
          cached["probe_observations"] = nlohmann::json::object();
          for (const auto &[path, value] : probeInputs.observations) cached["probe_observations"][path_text(path)] = value;
          bool changed = false;
          (void)write_text_if_changed(
              identityCache, cached.dump(2) + "\n", changed);
        }
        catch (const nlohmann::json::exception &) {}
      }
      return identity;
    }

  std::optional<vix::diagnostics::Diagnostic> native_toolchain_observation_diagnostic(
      const NativeToolchainIdentity &identity, NativeLanguage language)
  {
    const std::string prefix = language == NativeLanguage::c ? "native C compilation requires " : "native C++ compilation requires ";
    vix::diagnostics::Diagnostic finding;
    finding.identity = "engine.native_build"; finding.code = "engine.native_build";
    finding.origin = "native toolchain observation"; finding.severity = vix::diagnostics::Severity::error;
    finding.category = vix::diagnostics::Category::toolchain;
    if (identity.compilerPath.empty() || identity.compilerPath.starts_with("unresolved-sha256:"))
    {
      finding.domainCode = "compiler_missing";
      finding.title = prefix + "an available compiler; the selected executable was not found";
    }
    else if (!identity.compilerProgramsIssue.empty())
    {
      finding.domainCode = "compiler_program_observation";
      finding.title = prefix + "verified execution tools: " + identity.compilerProgramsIssue;
    }
    else if (identity.compilerFamily.empty() || identity.compilerFamily == "unknown" || identity.compilerTarget.empty() ||
        identity.compilerTarget == "unknown" || !identity.dataLayout.valid())
    {
      finding.domainCode = "compiler_facts_unavailable";
      finding.title = prefix + "complete compiler, target and data-layout observations";
    }
    else return std::nullopt;
    return finding;
  }

  std::string native_toolchain_identity_material(const NativeToolchainIdentity &tool)
  {
    auto result = tool.compilerPath + "\n" + tool.compilerFamily + "\n" + tool.compilerVersion + "\n" + tool.compilerTarget + "\n" +
        tool.cxxStandardLibrary + "\n" + tool.libstdcxxAbi + "\n" + std::to_string(tool.executableSize) + ":" + std::to_string(tool.executableMtimeTicks);
    if (!tool.executableContentIdentity.empty()) result += "\ncompiler-content-v1:" + tool.executableContentIdentity;
    result += "\n" + tool.dataLayout.identity();
    if (!tool.predefinedMacrosIdentity.empty()) result += "\ncompiler-predefines-v1:" + tool.predefinedMacrosIdentity;
    if (!tool.compilerProgramsIdentity.empty()) result += "\ncompiler-programs-v1:" + tool.compilerProgramsIdentity;
    if (!tool.buildEnvironmentIdentity.empty()) result += "\nbuild-environment-v1:" + tool.buildEnvironmentIdentity;
    if (!tool.sysroot.empty()) result += "\nexplicit-sysroot-v1:" + path_text(tool.sysroot);
    if (tool.observedSysroot) result += "\nreported-sysroot-v1:" + path_text(*tool.observedSysroot);
    if (tool.resolvedSysroot) result += "\nobserved-sysroot-v1:" + path_text(*tool.resolvedSysroot);
    for (const auto &[path, hash] : tool.probeInputHashes)
      result += "\nprobe-input:" + std::to_string(path_text(path).size()) + ":" + path_text(path) + ":" + hash;
    return result;
  }

}
