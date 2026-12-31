#include "NativeDriverLinkInputs.hpp"
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include "CompilerDriverCommand.hpp"
#include "CompilerToolQueryDirectory.hpp"
#include "NativeLtoTools.hpp"
#include "NativePathBindings.hpp"
#include "AppleTextStub.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ToolIdentity.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <functional>
#include <set>
namespace vix::engine::native::detail
{
  namespace fs = std::filesystem;
  namespace
  {
    constexpr std::size_t fileLimit = 512, observationLimit = 4096, visitLimit = 65536;
    constexpr std::uintmax_t fileLimitBytes = 128 * 1024 * 1024, totalLimitBytes = 256 * 1024 * 1024;
    bool complete(const process::Observation &value)
    { return value.started && value.exitCode == 0 && !value.terminatingSignal && !value.timedOut && !value.interrupted &&
        value.evidenceComplete && value.captureComplete && value.inputComplete && value.errorMessage.empty(); }
    std::string utf8(const fs::path &path)
    { const auto value = path.generic_u8string(); return {value.begin(), value.end()}; }

    std::optional<std::vector<std::string>> script_tokens(std::string_view bytes)
    {
      std::vector<std::string> tokens;
      for (std::size_t offset = 0; offset < bytes.size();)
      {
        const char c = bytes[offset];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ++offset; continue; }
        if (bytes.substr(offset).starts_with("/*"))
        {
          const auto end = bytes.find("*/", offset + 2);
          if (end == bytes.npos) return std::nullopt;
          offset = end + 2; continue;
        }
        if (c == '#') { const auto end = bytes.find('\n', offset); offset = end == bytes.npos ? bytes.size() : end + 1; continue; }
        if (c == '(' || c == ')' || c == ';' || c == ',') { tokens.emplace_back(1, c); ++offset; }
        else
        {
          const bool quoted = c == '"'; const auto begin = offset + (quoted ? 1 : 0); offset = begin;
          while (offset < bytes.size() && (quoted ? bytes[offset] != '"' :
              bytes[offset] != ' ' && bytes[offset] != '\t' && bytes[offset] != '\n' && bytes[offset] != '\r' &&
              bytes[offset] != '(' && bytes[offset] != ')' && bytes[offset] != ';' && bytes[offset] != ','))
          {
            if (static_cast<unsigned char>(bytes[offset]) < 32 || bytes[offset] == '\\' || bytes[offset] == '"') return std::nullopt;
            ++offset;
          }
          if (begin == offset || (quoted && offset == bytes.size())) return std::nullopt;
          tokens.emplace_back(bytes.substr(begin, offset - begin)); if (quoted) ++offset;
        }
        if (tokens.size() > 4096) return std::nullopt;
      }
      return tokens;
    }
  }

  std::optional<DarwinLinkerFlavor> darwin_linker_flavor_from_version(std::string_view bytes)
  {
    if (bytes.empty() || bytes.size() > 4096 || std::any_of(bytes.begin(), bytes.end(), [](unsigned char value) {
          return (value < 32 && value != '\n' && value != '\r' && value != '\t') || value == 127;
        })) return std::nullopt;
    std::optional<DarwinLinkerFlavor> found;
    for (std::size_t offset = 0; offset < bytes.size();)
    {
      const auto end = bytes.find('\n', offset);
      auto line = bytes.substr(offset, end == bytes.npos ? bytes.size() - offset : end - offset);
      while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
      std::optional<DarwinLinkerFlavor> flavor;
      const auto llvm = line.find("LLD ");
      if (llvm != line.npos && (!llvm || line[llvm - 1] == ' ' || line[llvm - 1] == '\t') &&
          llvm + 4 < line.size() && line[llvm + 4] >= '0' && line[llvm + 4] <= '9') flavor = DarwinLinkerFlavor::llvm;
      if (line.starts_with("@(#)PROGRAM:ld"))
        for (const auto marker : {std::string_view{"PROJECT:ld64-"}, std::string_view{"PROJECT:ld-"}})
          if (const auto project = line.find(marker); project != line.npos && project + marker.size() < line.size() &&
              line[project + marker.size()] >= '0' && line[project + marker.size()] <= '9')
          {
            if (flavor && *flavor != DarwinLinkerFlavor::apple) return std::nullopt;
            flavor = DarwinLinkerFlavor::apple;
          }
      if (flavor)
      {
        if (found && *found != *flavor) return std::nullopt;
        found = flavor;
      }
      if (end == bytes.npos) break;
      offset = end + 1;
    }
    return found;
  }

  NativeDriverLinkInputs observe_native_driver_link_inputs(const std::vector<std::string> &command,
      const std::vector<fs::path> &trackedOperands, const fs::path &projectRoot, const NativeSourcePlatform &platform,
      InputFingerprintSession &fingerprints, const process::ObservationOptions *observation,
      const NativeToolchainEnvironment *environment, NativeDriverLinkObservationSession *session)
  {
    NativeDriverLinkInputs result;
    if (command.empty()) { result.issue = "target runtime query requires a selected compiler"; return result; }
    CompilerToolQueryDirectory temporary;
    if (temporary.path.empty()) { result.issue = "cannot claim target runtime query directory"; return result; }
    const auto object = temporary.path / "input.o", output = temporary.path / "output";
    { std::ofstream input(object, std::ios::binary); if (!input) { result.issue = "cannot prepare target runtime query input"; return result; } }
    std::set<std::string> operands;
    for (const auto &path : trackedOperands) operands.insert(path.string());
    process::Command query; query.argv = {command.front(), "-###"};
    for (std::size_t index = 1; index < command.size(); ++index)
    {
      const auto &argument = command[index];
      if (argument == "-o" && index + 1 < command.size())
      { query.argv.insert(query.argv.end(), {"-o", output.string()}); ++index; }
      else if ((argument == "-Map" || argument == "-map") && index + 2 < command.size() && command[index + 1] == "-Xlinker")
      { query.argv.insert(query.argv.end(), {argument, "-Xlinker", (temporary.path / "output.map").string()}); index += 2; }
      else query.argv.push_back(operands.contains(argument) ? object.string() : argument);
    }
    query.workingDirectory = projectRoot; query.mergeStdErr = false;
    query.environment.emplace_back("LC_ALL", "C"); if (environment) environment->apply(query);
    auto options = observation ? *observation : process::ObservationOptions{};
    options.standardInput = std::string_view{}; options.inheritOutput = false; options.sink = {};
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    options.retainedBytes = std::min(options.retainedBytes, std::size_t{1024 * 1024});
    if (options.timeout == std::chrono::milliseconds{} || options.timeout > std::chrono::seconds{15}) options.timeout = std::chrono::seconds{15};
    const auto evidence = process::observe(query, options);
    const auto selected = complete(evidence) ? vix::engine::detail::compiler_driver_output_command(
        evidence.stdoutEvidence + evidence.stderrEvidence, output) : std::nullopt;
    if (!selected) { result.issue = "cannot observe a complete target runtime link command from the selected driver"; return result; }

    std::size_t visits = 0;
    std::uintmax_t bytes = 0;
    std::set<fs::path> admitted, activeScripts;
    const auto visit = [&] { return ++visits <= visitLimit; };
    const auto absolute = [&](const fs::path &path) { return normalize_dependency_path(path.is_absolute() ? path : projectRoot / path); };
    const auto observe = [&](const fs::path &path, bool follow = true) {
      if (!visit() || utf8(path).size() > 4096 || result.observations.size() >= observationLimit) return false;
      std::error_code error;
      const auto key = follow ? fs::weakly_canonical(path, error) : path;
      if (error) return false;
      const auto value = fingerprints.file_observation_identity(key, follow); if (!value) return false;
      const auto [old, inserted] = result.observations.emplace(key, *value);
      if (inserted || old->second == *value) return true;
      if (follow != !vix::engine::detail::is_native_file_binding_identity(old->second))
      {
        if (fingerprints.file_observation_identity(key, !vix::engine::detail::is_native_file_binding_identity(old->second)) != old->second) return false;
        if (follow) old->second = *value;
        return true;
      }
      return false;
    };
    std::string bindingIssue;
    const auto bindings = [&](const fs::path &path) {
      return observe_native_path_bindings(path, [&](const fs::path &directory, bool follow) { return observe(directory, follow); }, visit, bindingIssue);
    };
    const auto parentObservation = [&](fs::path path) {
      for (;;)
      {
        if (!observe(path)) return false;
        std::error_code error;
        if (fs::exists(path, error) && !error) return true;
        if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return false;
        const auto parent = path.parent_path(); if (parent.empty() || parent == path) return false; path = parent;
      }
    };
    std::vector<fs::path> roots, frameworkRoots;
    fs::path sysroot;
    bool appleDylibsFirst = false;
    const auto &arguments = *selected;
    if (platform.operatingSystem == NativeOperatingSystem::macos)
    {
      for (const auto &argument : arguments)
        if (argument == "-search_dylibs_first") appleDylibsFirst = true;
        else if (argument == "-search_paths_first") appleDylibsFirst = false;
    }
    for (std::size_t index = 1; index < arguments.size(); ++index)
    {
      std::optional<fs::path> root;
      if ((arguments[index] == "--sysroot" || arguments[index] == "-syslibroot") && index + 1 < arguments.size()) root = absolute(arguments[++index]);
      else if (arguments[index].starts_with("--sysroot=")) root = absolute(fs::path{arguments[index].substr(10)});
      if (!root) continue;
      if (platform.operatingSystem == NativeOperatingSystem::macos && *root == fs::path{"/"})
      { sysroot.clear(); continue; }
      if (platform.operatingSystem == NativeOperatingSystem::macos && !sysroot.empty() && sysroot != *root)
      { result.issue = "multiple Darwin SDK roots require an explicit overlay contract; one native sysroot was requested"; return result; }
      sysroot = *root;
    }
    if (!fs::path{arguments.front()}.is_absolute())
    { result.issue = "target driver did not identify an absolute linker executable"; return result; }
    const auto linkerIdentity = executable_file_identity(arguments.front(), projectRoot, environment, &fingerprints, &result.observations);
    if (linkerIdentity.starts_with("unresolved:") || linkerIdentity.starts_with("unreadable:") || linkerIdentity.starts_with("unstable-or-unreadable-tool:"))
    { result.issue = "cannot verify the actual target linker reported by the driver"; return result; }
    std::optional<DarwinLinkerFlavor> darwin;
    if (platform.operatingSystem == NativeOperatingSystem::macos)
    {
      const auto key = utf8(projectRoot) + '\n' + linkerIdentity;
      if (session)
        if (const auto found = session->darwinLinkers.find(key); found != session->darwinLinkers.end()) darwin = found->second;
      if (!darwin)
      {
        const auto deadline = std::chrono::steady_clock::now() + options.timeout;
        for (const auto flag : {"--version", "-v"})
        {
          auto versionOptions = options;
          versionOptions.retainedBytes = 4096;
          versionOptions.timeout = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
          if (versionOptions.timeout <= std::chrono::milliseconds::zero()) break;
          process::Command version; version.argv = {arguments.front(), flag};
          version.workingDirectory = projectRoot; version.environment = query.environment; version.inheritEnvironment = query.inheritEnvironment;
          const auto versionEvidence = process::observe(version, versionOptions);
          if (complete(versionEvidence)) darwin = darwin_linker_flavor_from_version(versionEvidence.stdoutEvidence + versionEvidence.stderrEvidence);
          if (darwin) break;
        }
        if (!darwin) { result.issue = "cannot establish Darwin linker search semantics from complete Apple ld or Mach-O LLD version evidence"; return result; }
        if (session) session->darwinLinkers.emplace(key, *darwin);
      }
    }
    const auto appleSearchRoot = [&](std::vector<fs::path> &paths, const fs::path &raw, bool standard) {
      if (!sysroot.empty() && raw.is_absolute())
      {
        const auto rebased = absolute(sysroot / raw.relative_path());
        if (!bindings(rebased) || !observe(rebased) || !parentObservation(rebased)) return false;
        std::error_code error; const auto status = fs::status(rebased, error);
        if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return false;
        if (!error && fs::is_directory(status)) { paths.push_back(rebased); return true; }
      }
      // One explicit SDK excludes absent standard directories rather than
      // silently searching the host's libraries or frameworks.
      if (standard && !sysroot.empty()) return true;
      const auto path = absolute(raw);
      if (!bindings(path) || !observe(path) || !parentObservation(path)) return false;
      std::error_code error; const auto status = fs::status(path, error);
      if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return false;
      if (!error && fs::is_directory(status)) paths.push_back(path);
      return true;
    };
    for (std::size_t index = 1; index < arguments.size(); ++index)
    {
      std::optional<fs::path> libraryPath, frameworkPath;
      if (arguments[index] == "-L" && index + 1 < arguments.size()) libraryPath = arguments[++index];
      else if (arguments[index].starts_with("-L") && arguments[index].size() > 2) libraryPath = arguments[index].substr(2);
      else if (platform.operatingSystem == NativeOperatingSystem::macos && arguments[index] == "-F" && index + 1 < arguments.size()) frameworkPath = arguments[++index];
      else if (platform.operatingSystem == NativeOperatingSystem::macos && arguments[index].starts_with("-F") && arguments[index].size() > 2) frameworkPath = arguments[index].substr(2);
      if (libraryPath)
      {
        if (darwin)
        { if (!appleSearchRoot(roots, *libraryPath, false)) { result.issue = "cannot observe Darwin library search rebasing"; return result; } }
        else roots.push_back(absolute(*libraryPath));
      }
      if (frameworkPath && !appleSearchRoot(frameworkRoots, *frameworkPath, false))
      { result.issue = "cannot observe Darwin framework search rebasing"; return result; }
    }
    if (darwin && std::find(arguments.begin(), arguments.end(), "-Z") == arguments.end())
    {
      if (!appleSearchRoot(roots, fs::path{"/usr/lib"}, true) || !appleSearchRoot(roots, fs::path{"/usr/local/lib"}, true) ||
          !appleSearchRoot(frameworkRoots, fs::path{"/Library/Frameworks"}, true) ||
          !appleSearchRoot(frameworkRoots, fs::path{"/System/Library/Frameworks"}, true))
      { result.issue = "cannot observe Darwin SDK standard search directories"; return result; }
    }
    if (roots.size() > 128) { result.issue = "target runtime library search exceeds 128 directories"; return result; }
    if (frameworkRoots.size() > 128) { result.issue = "target SDK framework search exceeds 128 directories"; return result; }
    for (const auto &root : roots)
      if (!bindings(root) || !parentObservation(root)) { result.issue = "cannot observe target runtime library search"; return result; }
    for (const auto &root : frameworkRoots)
      if (!bindings(root) || !parentObservation(root)) { result.issue = "cannot observe target SDK framework search"; return result; }
    std::function<bool(const fs::path &, bool)> admit;
    std::function<bool(std::string_view, bool)> library;
    // Refuse competing stub/image providers instead of guessing a linker's
    // version-dependent preference. Both misses and path bindings are observed.
    const auto appleCandidate = [&](const fs::path &image) -> std::optional<fs::path> {
      auto stub = image;
      stub.replace_extension(".tbd");
      std::optional<fs::path> found;
      for (unsigned index = 0; index < (stub == image ? 1u : 2u); ++index)
      {
        const auto &path = index == 0 ? stub : image;
        if (!bindings(path) || !observe(path) || !parentObservation(path.parent_path()))
        { result.issue = "cannot observe macOS SDK image/text-stub lookup: " + path.string(); return std::nullopt; }
        std::error_code error; const auto status = fs::status(path, error);
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) continue;
        if (error || (fs::exists(status) && !fs::is_regular_file(status)))
        { result.issue = "macOS SDK image/text-stub lookup is unreadable or not a regular file: " + path.string(); return std::nullopt; }
        if (fs::is_regular_file(status))
        {
          if (found) { result.issue = "ambiguous macOS SDK input has both image and text-stub providers: " + image.string(); return std::nullopt; }
          found = path;
        }
      }
      return found;
    };
    const auto appleDependencyFile = [&](std::string_view name) -> std::optional<fs::path> {
      // Install names use target POSIX syntax even when the observer is built
      // for Windows. Do not let host path parsing reinterpret a target name.
      if (name.empty() || name.size() > 4096 || name.front() != '/' || name.back() == '/' ||
          name.find_first_of("\\:") != name.npos || std::any_of(name.begin(), name.end(), [](unsigned char value) {
            return value < 32 || value == 127;
          }))
      { result.issue = "macOS SDK dependency requires an absolute POSIX install name: " + std::string{name}; return std::nullopt; }
      for (std::size_t offset = 1; offset < name.size();)
      {
        const auto end = name.find('/', offset);
        const auto part = name.substr(offset, end == name.npos ? name.size() - offset : end - offset);
        if (part.empty() || part == "." || part == "..")
        { result.issue = "macOS SDK dependency contains an invalid install-name component"; return std::nullopt; }
        if (end == name.npos) break;
        offset = end + 1;
      }
      const auto path = [](std::string_view value) { return fs::path{std::u8string{value.begin(), value.end()}}; };
      const auto leaf = name.substr(name.rfind('/') + 1);
      const auto dot = leaf.rfind('.');
      const auto stem = dot == leaf.npos ? leaf : leaf.substr(0, dot);
      const auto marker = name.rfind(".framework/");
      const bool appleFramework = name.find("/" + std::string{leaf} + ".framework/") != name.npos;
      const bool llvmFramework = name.ends_with(std::string{stem} + ".framework/" + std::string{stem});
      if ((*darwin == DarwinLinkerFlavor::apple && appleFramework) ||
          (*darwin == DarwinLinkerFlavor::llvm && llvmFramework))
      {
        const auto begin = name.rfind('/', marker);
        const auto suffix = name.substr(begin + 1);
        for (const auto &root : frameworkRoots)
        {
          const auto file = appleCandidate(root / path(suffix));
          if (file || !result.issue.empty()) return file;
        }
      }
      else if (!(*darwin == DarwinLinkerFlavor::apple && marker != name.npos && leaf.ends_with(".dylib")))
        for (const auto &root : roots)
        {
          const auto file = appleCandidate(root / path(*darwin == DarwinLinkerFlavor::llvm ? std::string{stem} + ".dylib" : std::string{leaf}));
          if (file || !result.issue.empty()) return file;
          if (*darwin == DarwinLinkerFlavor::llvm)
          {
            const auto shared = root / path(std::string{stem} + ".so");
            if (!bindings(shared) || !observe(shared) || !parentObservation(shared.parent_path()))
            { result.issue = "cannot observe indirect Darwin shared-library lookup"; return std::nullopt; }
            std::error_code error; const auto status = fs::status(shared, error);
            if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory)
            { result.issue = "cannot read indirect Darwin shared-library provider"; return std::nullopt; }
            if (!error && fs::is_regular_file(status)) return shared;
            if (!error && fs::exists(status))
            { result.issue = "indirect Darwin shared-library provider is not a regular file"; return std::nullopt; }
          }
        }
      // The embedded-document fallback precedes the final unrooted lookup in
      // Mach-O LLD. With an explicit SDK, never certify a host file instead.
      if (!sysroot.empty()) return appleCandidate(sysroot / path(name.substr(1)));
      return std::nullopt;
    };
    const auto appleInstallName = [&](std::string_view name) {
      const auto file = appleDependencyFile(name);
      if (!file) { if (result.issue.empty()) result.issue = "macOS SDK dependency is missing or unreadable: " + std::string{name}; return false; }
      return admit(*file, false);
    };
    const auto framework = [&](std::string_view name) {
      if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\\0", 0, 3) != name.npos) return false;
      for (const auto &root : frameworkRoots)
      {
        const auto file = appleCandidate(root / (std::string{name} + ".framework") / std::string{name});
        if (!result.issue.empty()) return false;
        if (file) return admit(*file, false);
      }
      result.issue = "selected target SDK framework is missing: " + std::string{name}; return false;
    };
    library = [&](std::string_view name, bool staticOnly) {
      if (name.empty() || name.find_first_of("/\\\0", 0, 3) != name.npos) return false;
      std::vector<std::string> candidates;
      if (name.front() == ':') candidates.emplace_back(name.substr(1));
      else if (platform.operatingSystem == NativeOperatingSystem::macos && name.ends_with(".o")) candidates.emplace_back(name);
      else
      {
        if (!staticOnly && platform.operatingSystem != NativeOperatingSystem::wasi)
        {
          if (platform.operatingSystem == NativeOperatingSystem::macos)
          {
            candidates.push_back("lib" + std::string{name} + ".dylib");
            candidates.push_back("lib" + std::string{name} + ".tbd");
            candidates.push_back("lib" + std::string{name} + ".so");
          }
          else candidates.push_back("lib" + std::string{name} + ".so");
        }
        candidates.push_back("lib" + std::string{name} + ".a");
      }
      // Darwin's search mode is global and its last occurrence wins. In
      // dylibs-first mode, all dynamic candidates precede every archive path.
      const auto passes = appleDylibsFirst && !staticOnly && name.front() != ':' && !name.ends_with(".o") ?
          (*darwin == DarwinLinkerFlavor::apple ? 3u : 2u) : 1u;
      for (unsigned pass = 0; pass < passes; ++pass)
      for (const auto &root : roots) for (const auto &candidate : candidates)
      {
        const auto path = root / candidate;
        if (passes == 2 && ((pass == 0) == (path.extension() == ".a"))) continue;
        if (passes == 3 && (path.extension() == ".a" ? pass != 2 : path.extension() == ".so" ? pass != 1 : pass != 0)) continue;
        if (platform.operatingSystem == NativeOperatingSystem::macos && path.extension() == ".dylib")
        {
          const auto selectedFile = appleCandidate(path);
          if (!result.issue.empty()) return false;
          if (selectedFile) return admit(*selectedFile, staticOnly);
          continue;
        }
        if (platform.operatingSystem == NativeOperatingSystem::macos && path.extension() == ".tbd") continue;
        if (!observe(path) || !parentObservation(path.parent_path())) return false;
        std::error_code error; const auto status = fs::status(path, error);
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) continue;
        if (error) return false;
        if (fs::is_regular_file(status)) return admit(path, staticOnly);
        if (fs::exists(status)) return false;
      }
      result.issue = "selected target runtime library is missing: -l" + std::string{name}; return false;
    };
    admit = [&](const fs::path &declared, bool staticOnly) {
      if (platform.operatingSystem == NativeOperatingSystem::macos &&
          (activeScripts.contains(declared) || activeScripts.size() >= 32))
      { result.issue = "macOS SDK dependency graph is cyclic or exceeds its depth limit"; return false; }
      if (!visit() || activeScripts.contains(declared)) return false;
      if (admitted.contains(declared)) return true;
      if (admitted.size() >= fileLimit || !bindings(declared) || !observe(declared) || !parentObservation(declared.parent_path())) return false;
      std::error_code error; const auto size = fs::file_size(declared, error);
      if (error || size > fileLimitBytes || size > totalLimitBytes - bytes) return false;
      const auto hash = fingerprints.sha256_file_identity_bounded(declared, fileLimitBytes);
      const auto resolved = fs::canonical(declared, error);
      if (!hash || error) return false;
      bytes += size; admitted.insert(declared);
      NativeConfigurationInput input{declared, *hash}; input.resolvedPathAtLoad = resolved; input.maximumBytes = fileLimitBytes;
      result.files.push_back(std::move(input));
      const auto information = inspect_native_artifact(declared);
      if (information.valid())
      {
        const auto issue = native_artifact_target_issue(information, platform, information.archive || declared.extension() == ".a");
        if (!issue.empty()) { result.issue = "selected runtime artifact is incompatible: " + issue; return false; }
        if (platform.operatingSystem == NativeOperatingSystem::macos)
        {
          activeScripts.insert(declared);
          for (const auto &machine : information.machines)
            if (machine.architecture == platform.architecture)
              for (const auto &reference : machine.appleLibraries)
                if (reference.kind != NativeAppleLibraryKind::identity && reference.kind != NativeAppleLibraryKind::rpath &&
                    !appleInstallName(reference.name)) return false;
          activeScripts.erase(declared);
        }
        return true;
      }
      if (platform.operatingSystem == NativeOperatingSystem::macos)
      {
        if (staticOnly || size > 4 * 1024 * 1024)
        { result.issue = "selected macOS SDK text stub is not a static archive or exceeds its metadata limit: " + declared.string(); return false; }
        std::ifstream stream(declared, std::ios::binary);
        std::string text(static_cast<std::size_t>(size), '\0'); stream.read(text.data(), static_cast<std::streamsize>(text.size()));
        const auto stub = stream && stream.gcount() == static_cast<std::streamsize>(text.size()) ? parse_apple_text_stub(text) : AppleTextStub{};
        if (!stub.valid()) { result.issue = "cannot qualify selected macOS SDK text stub: " + declared.string() + ": " + stub.issue; return false; }
        const auto target = platform.architecture == NativeArchitecture::aarch64 ? std::string_view{"arm64-macos"} :
            platform.architecture == NativeArchitecture::x86_64 ? std::string_view{"x86_64-macos"} : std::string_view{};
        const auto applicable = [&](const auto &targets) { return !target.empty() && std::find(targets.begin(), targets.end(), target) != targets.end(); };
        std::map<std::string, const AppleTextStubDocument *> embedded;
        for (const auto &document : stub.documents)
          if (applicable(document.targets) && !embedded.emplace(document.installName, &document).second)
          { result.issue = "macOS SDK text stub has competing embedded providers for the selected target"; return false; }
        if (!applicable(stub.documents.front().targets))
        { result.issue = "macOS SDK text stub has no compatible architecture/platform target: " + declared.string(); return false; }
        std::set<std::string> active, completeDocuments;
        std::function<bool(const AppleTextStubDocument &, unsigned)> inspect;
        inspect = [&](const AppleTextStubDocument &document, unsigned depth) {
          if (depth > 32 || !visit() || active.contains(document.installName))
          { result.issue = "macOS SDK text-stub reexport graph is cyclic or exceeds its depth/visit limit"; return false; }
          if (completeDocuments.contains(document.installName)) return true;
          active.insert(document.installName);
          for (const auto &group : document.reexports)
            if (applicable(group.targets))
              for (const auto &name : group.libraries)
              {
                // Both Apple ld and Mach-O LLD prefer external search-path/SDK
                // providers to an embedded document. Observe their misses too.
                const auto file = appleDependencyFile(name);
                if (!result.issue.empty()) return false;
                if (file) { if (!admit(*file, false)) return false; }
                else if (const auto found = embedded.find(name); found != embedded.end())
                { if (!inspect(*found->second, depth + 1)) return false; }
                else { result.issue = "macOS SDK dependency is missing or unreadable: " + name; return false; }
              }
          active.erase(document.installName); completeDocuments.insert(document.installName); return true;
        };
        activeScripts.insert(declared);
        if (!inspect(stub.documents.front(), 0)) return false;
        activeScripts.erase(declared); return true;
      }
      if (platform.operatingSystem == NativeOperatingSystem::wasi)
      { result.issue = "selected WASI runtime input is not a valid WebAssembly object or archive: " + declared.string(); return false; }
      if (size > 16384) return false;
      std::ifstream stream(declared, std::ios::binary);
      std::string script(static_cast<std::size_t>(size), '\0'); stream.read(script.data(), static_cast<std::streamsize>(script.size()));
      if (!stream || stream.gcount() != static_cast<std::streamsize>(script.size())) return false;
      const auto tokens = script_tokens(script); if (!tokens || tokens->empty()) return false;
      activeScripts.insert(declared);
      unsigned depth = 0; bool wantsOpen = false;
      for (std::size_t index = 0; index < tokens->size(); ++index)
      {
        const auto &token = (*tokens)[index];
        // OUTPUT_FORMAT adds no input or search path. The actual files and
        // published artifact are independently admitted by machine format.
        if (!depth && !wantsOpen && token == "OUTPUT_FORMAT")
        {
          if (++index == tokens->size() || (*tokens)[index] != "(") return false;
          unsigned formats = 0; bool wantName = true;
          for (++index; index < tokens->size() && (*tokens)[index] != ")"; ++index)
          {
            const auto &name = (*tokens)[index];
            if (!wantName) { if (name != ",") return false; wantName = true; continue; }
            if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != name.npos) return false;
            ++formats; wantName = false;
          }
          if (index == tokens->size() || wantName || (formats != 1 && formats != 3)) return false;
          continue;
        }
        if (token == "INPUT" || token == "GROUP" || token == "AS_NEEDED") { if (wantsOpen) return false; wantsOpen = true; }
        else if (token == "(") { if (!wantsOpen || depth >= 32) return false; ++depth; wantsOpen = false; }
        else if (token == ")") { if (!depth || wantsOpen) return false; --depth; }
        else if (token == ";" || token == ",") { if (wantsOpen) return false; }
        else
        {
          if (!depth || wantsOpen) return false;
          if (token.starts_with("-l")) { if (!library(std::string_view{token}.substr(2), staticOnly)) return false; }
          else
          {
            std::string_view name{token};
            const bool forceRoot = name.starts_with("=") || name.starts_with("$SYSROOT");
            if (forceRoot) name.remove_prefix(name.starts_with("=") ? 1 : 8);
            const fs::path path{name};
            const auto relativeScript = sysroot.empty() ? fs::path{} : resolved.lexically_relative(fs::weakly_canonical(sysroot, error));
            if (error) return false;
            const bool insideRoot = !relativeScript.empty() && *relativeScript.begin() != "..";
            if (forceRoot || (path.is_absolute() && insideRoot))
            {
              if (sysroot.empty() || !path.is_absolute() || !admit(sysroot / path.relative_path(), staticOnly)) return false;
            }
            else if (path.is_absolute()) { if (!admit(path, staticOnly)) return false; }
            else
            {
              // GNU INPUT/GROUP search: script directory, working directory,
              // then the driver's ordered library paths. Observe misses too.
              std::vector<fs::path> searches{declared.parent_path(), projectRoot};
              searches.insert(searches.end(), roots.begin(), roots.end());
              bool found = false;
              for (const auto &search : searches)
              {
                const auto candidate = normalize_dependency_path(search / path);
                if (!bindings(candidate) || !observe(candidate) || !parentObservation(candidate.parent_path())) return false;
                const auto status = fs::status(candidate, error);
                if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) { error.clear(); continue; }
                if (error) return false;
                if (!fs::exists(status)) continue;
                if (!fs::is_regular_file(status) || !admit(candidate, staticOnly)) return false;
                found = true; break;
              }
              if (!found) return false;
            }
          }
        }
      }
      activeScripts.erase(declared); return !depth && !wantsOpen;
    };
    bool staticOnly = false;
    std::vector<bool> states;
    for (std::size_t index = 1; index < arguments.size(); ++index)
    {
      const std::string_view argument = arguments[index];
      if (platform.operatingSystem == NativeOperatingSystem::macos)
      {
        if (argument == "-framework" || argument == "-weak_framework" || argument == "-reexport_framework")
        {
          if (++index == arguments.size() || !framework(arguments[index]))
          { if (result.issue.empty()) result.issue = "cannot verify selected target SDK framework"; return result; }
          continue;
        }
        if (argument == "-F") { if (++index == arguments.size()) { result.issue = "incomplete Apple framework search evidence"; return result; } continue; }
        if (argument == "-platform_version")
        {
          if (arguments.size() - index <= 3) { result.issue = "incomplete Apple linker platform evidence"; return result; }
          index += 3; continue;
        }
        if (argument == "-arch" || argument == "-syslibroot" || argument == "-install_name" ||
            argument == "-compatibility_version" || argument == "-current_version")
        {
          if (++index == arguments.size()) { result.issue = "incomplete Apple linker option evidence"; return result; }
          continue;
        }
        if (argument == "-lto_library")
        {
          if (++index == arguments.size()) { result.issue = "incomplete Apple linker LTO-library evidence"; return result; }
          const auto file = absolute(fs::path{arguments[index]});
          if (!bindings(file) || !observe(file) || !parentObservation(file.parent_path()))
          { result.issue = "cannot observe Apple linker LTO-library selection"; return result; }
          std::error_code error;
          if (!fs::exists(file, error) && (!error || error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory)) continue;
          const auto fileBytes = fs::file_size(file, error);
          const auto resolved = !error ? fs::canonical(file, error) : fs::path{};
          const auto hash = !error && fileBytes <= fileLimitBytes && fileBytes <= totalLimitBytes - bytes ?
              fingerprints.sha256_file_identity_bounded(resolved, fileLimitBytes) : std::nullopt;
          if (!hash || result.files.size() >= fileLimit)
          { result.issue = "cannot verify Apple linker LTO-library contents within the runtime observation budget"; return result; }
          NativeConfigurationInput input{file, *hash}; input.resolvedPathAtLoad = resolved; input.maximumBytes = fileLimitBytes;
          bytes += fileBytes; result.files.push_back(std::move(input)); continue;
        }
      }
      if (argument == "-static" || argument == "-Bstatic") { staticOnly = true; continue; }
      if (argument == "-Bdynamic") { staticOnly = false; continue; }
      if (argument == "--push-state") { states.push_back(staticOnly); continue; }
      if (argument == "--pop-state") { if (states.empty()) { result.issue = "unbalanced target linker state"; return result; } staticOnly = states.back(); states.pop_back(); continue; }
      if (argument.starts_with("-l") && argument.size() > 2)
      { if (!library(argument.substr(2), staticOnly)) { if (result.issue.empty()) result.issue = "cannot verify selected target runtime library inputs: -l" + std::string{argument.substr(2)}; return result; } }
      else if (argument == "-o" || argument == "-L" || argument == "-m" || argument == "-dynamic-linker" || argument == "--dynamic-linker" ||
          argument == "-z" || argument == "-soname" || argument == "--soname" || argument == "-rpath" || argument == "-rpath-link" ||
          argument == "-Map" || argument == "--Map" || argument == "-map" || argument == "-u" || argument == "-e" || argument == "--defsym") ++index;
      else if (!argument.empty() && argument.front() != '-')
      {
        const auto path = absolute(fs::path{argument});
        if (path == object) continue;
        if (!admit(path, staticOnly)) { if (result.issue.empty()) result.issue = "cannot verify selected target CRT, runtime or linker-script input: " + path.string(); return result; }
      }
    }
    if (!states.empty() || !fingerprints.valid()) { result.issue = "target runtime observations were incomplete or changed"; return result; }
    std::string material{"native-driver-link-inputs-v1\n"};
    if (darwin) material += *darwin == DarwinLinkerFlavor::apple ? "apple-ld-lookup-v2\n" : "llvm-macho-lookup-v2\n";
    material += std::to_string(linkerIdentity.size()) + ":" + linkerIdentity + "\n";
    for (const auto &input : result.files) material += native_tool_input_identity(input) + "\n";
    result.identity = sha256_hex(material); return result;
  }
}
