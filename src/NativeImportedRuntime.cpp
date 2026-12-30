#include "NativeImportedRuntime.hpp"
#include "NativeArtifactNaming.hpp"
#include "NativePathBindings.hpp"
#include "AndroidSdkLayout.hpp"
#include "NativeEnvironmentValue.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <array>
namespace vix::engine::native::detail
{
  namespace fs = std::filesystem;
  namespace
  {
    constexpr std::uintmax_t libraryLimit = 64 * 1024 * 1024;
    // These are platform/compiler runtimes, not a fallback package provider.
    // Other backends must define their own explicit platform policy.
    std::string runtime_key(std::string name, const NativeSourcePlatform &platform)
    {
      if (platform.operatingSystem == NativeOperatingSystem::windows)
        for (auto &value : name) if (value >= 'A' && value <= 'Z') value = static_cast<char>(value - 'A' + 'a');
      return name;
    }
    std::optional<std::string> dependency_key(std::string_view name, const NativeSourcePlatform &platform)
    {
      if (platform.operatingSystem == NativeOperatingSystem::macos)
      {
        for (const auto prefix : {"@rpath/", "@loader_path/", "/usr/lib/"})
          if (name.starts_with(prefix)) { name.remove_prefix(std::string_view{prefix}.size()); break; }
      }
      if (name.empty() || name.find_first_of("/\\:") != name.npos) return std::nullopt;
      return runtime_key(std::string{name}, platform);
    }
    std::set<std::string> closure(const std::string &root,
        const std::map<std::string, const NativeTarget *> &targets)
    {
      std::set<std::string> result;
      std::vector<std::string> pending{root};
      while (!pending.empty())
      {
        auto name = std::move(pending.back()); pending.pop_back();
        if (!result.insert(name).second) continue;
        for (const auto &use : targets.at(name)->uses) pending.push_back(use.target);
      }
      return result;
    }
    bool retain(NativeBuildPlan &plan, const fs::path &file, const std::string &sha,
        bool snapshot)
    {
      std::error_code error;
      const auto resolved = fs::canonical(file, error);
      if (error) return false;
      const auto previous = std::find_if(plan.configurationInputs.begin(), plan.configurationInputs.end(),
          [&](const auto &input) { return input.path == file; });
      if (previous != plan.configurationInputs.end())
      {
        if (previous->sha256 != sha || previous->resolvedPathAtLoad != resolved) return false;
      }
      else plan.configurationInputs.push_back({file, sha, false, {}, resolved, {}, libraryLimit});
      if (snapshot)
      {
        const auto found = std::find_if(plan.inputSnapshot.configurationInputs.begin(), plan.inputSnapshot.configurationInputs.end(),
            [&](const auto &input) { return input.path == file; });
        if (found == plan.inputSnapshot.configurationInputs.end())
          plan.inputSnapshot.configurationInputs.push_back({file, sha, false, {}, resolved, {}, libraryLimit});
        else if (found->sha256 != sha || found->resolvedPathAtLoad != resolved) return false;
      }
      return true;
    }
  }
  ImportedRuntimeLibraries inspect_imported_runtimes(NativeBuildPlan &plan,
      const std::map<std::string, const NativeTarget *> &targets,
      const std::set<std::string> &selected, NativeBuildRole role,
      InputFingerprintSession &observations, const NativeSourcePlatform &platform,
      const NativeToolchainIdentity *toolchain, std::map<fs::path, std::string> &toolObservations)
  {
    ImportedRuntimeLibraries libraries;
    std::map<std::string, std::string> names;
    std::uintmax_t total = 0;
    const auto fail = [&](const std::string &name, const std::string &message) {
      plan.issues.push_back(name + ".runtime: " + message);
    };
    // A declared system name is admitted only by the selected Android SDK's
    // API-specific stub. libc++_shared is a deployable toolchain runtime, never
    // an OS provider. This finite lookup is not an SDK inventory or ABI proof.
    std::map<std::string, std::pair<bool, std::string>> platformNames;
    std::uintmax_t sdkBytes = 0;
    std::size_t visits = 0;
    std::string sdkIssue;
    const auto sdkPlatformRuntime = [&](std::string_view requested) {
      if (platform.operatingSystem != NativeOperatingSystem::android) return native_platform_runtime_name(requested, platform);
      const std::string name{requested};
      if (name == "libc++_shared.so")
      { sdkIssue = "libc++_shared.so requires an explicit deployable runtime provider"; return false; }
      if (const auto old = platformNames.find(name); old != platformNames.end())
      { sdkIssue = old->second.second; return old->second.first; }
      const auto reject = [&](const char *reason) { sdkIssue = reason; platformNames.emplace(name, std::pair{false, sdkIssue}); return false; };
      if (platformNames.size() >= 256 || !toolchain || !toolchain->observedSysroot || !toolchain->resolvedSysroot)
        return reject("selected Android SDK root could not be observed");
      const auto layout = android_sdk_layout(toolchain->compilerTarget);
      if (!layout) return reject("selected Android API or architecture could not be observed");
      const auto file = *toolchain->observedSysroot / "usr/lib" / layout->libraryTriple / std::to_string(layout->api) / name;
      const auto record = [&](const fs::path &path, bool follow) {
        std::error_code error; const auto key = follow ? fs::weakly_canonical(path, error) : path;
        if (error || toolObservations.size() >= 4096) return false;
        const auto value = observations.file_observation_identity(key, follow); if (!value) return false;
        const auto [old, inserted] = toolObservations.emplace(key, *value);
        if (inserted || old->second == *value) return true;
        const bool previousFollow = !old->second.starts_with("native-file-binding-v1:");
        if (previousFollow == follow || observations.file_observation_identity(key, previousFollow) != old->second) return false;
        if (follow) old->second = *value;
        return true;
      };
      const auto visit = [&] { return ++visits <= 65536; };
      if (!observe_native_path_bindings(file, record, visit, sdkIssue) || !record(file.parent_path(), true) || !record(file, true))
        return reject("selected Android SDK library binding changed or exceeded its observation budget");
      std::error_code error;
      if (!fs::is_regular_file(file, error) || error) return reject("library is unavailable in the selected Android SDK/API");
      const auto resolved = fs::canonical(file, error);
      const auto relative = resolved.lexically_relative(*toolchain->resolvedSysroot);
      if (error || relative.empty() || *relative.begin() == "..") return reject("Android SDK library resolves outside the selected SDK");
      const auto size = fs::file_size(file, error);
      if (error || size > libraryLimit || size > 64 * 1024 * 1024 - sdkBytes) return reject("Android SDK libraries exceed their 64 MiB content budget");
      const auto before = observations.sha256_file_identity_bounded(file, libraryLimit);
      std::string issue; const auto dynamic = before ? inspect_elf_dynamic(file, platform, issue) : std::nullopt;
      const auto after = sha256_file_bounded(file, libraryLimit);
      if (!before || before != after || !dynamic || !dynamic->sharedLibrary || dynamic->soname != name ||
          !retain(plan, file, *before, true)) return reject("selected Android SDK stub has incompatible metadata or unstable content");
      sdkBytes += size; platformNames.emplace(name, std::pair{true, std::string{}}); sdkIssue.clear(); return true;
    };
    for (const auto &name : selected)
    {
      const auto &target = *targets.at(name);
      if (!target.artifact || target.kind != TargetKind::shared_library) continue;
      if (!target.runtime || target.artifactRole != role)
      { fail(name, "shared import lacks a compatible explicit runtime contract"); return {}; }
      if (libraries.size() >= 256)
      { fail(name, "selected imported runtime closure exceeds 256 libraries"); return {}; }
      const auto &declaration = *target.runtime;
      if (sdkPlatformRuntime(declaration.name))
      { fail(name, "an imported provider cannot replace a platform runtime"); return {}; }
      for (const auto &system : declaration.system)
        if (!sdkPlatformRuntime(system))
        { fail(name, "unsupported platform runtime dependency: " + system + (sdkIssue.empty() ? "" : ": " + sdkIssue)); return {}; }
      const auto [owner, unique] = names.emplace(runtime_key(declaration.name, platform), name);
      if (!unique)
      { fail(name, "runtime loader name conflicts with provider " + owner->second); return {}; }
      if (plan.sdkUsage)
        for (const auto &[component, runtime] : plan.sdkUsage->managedRuntimeNames)
          if (runtime_key(runtime, platform) == runtime_key(declaration.name, platform))
          { fail(name, "runtime loader name conflicts with resolved SDK provider " + component); return {}; }
      for (const auto &other : selected)
      {
        const auto &local = *targets.at(other);
        if (!local.artifact && local.kind == TargetKind::shared_library &&
            runtime_key(native_artifact_names(local, *platform.operatingSystem).runtime, platform) == runtime_key(declaration.name, platform))
        { fail(name, "runtime loader name conflicts with compiled target " + other); return {}; }
      }
      const bool windows = platform.operatingSystem == NativeOperatingSystem::windows;
      if (windows != declaration.file.has_value())
      { fail(name, windows ? "Windows shared imports require runtime.file for the DLL and artifact for its import library" :
          "a separate runtime.file is supported only for a Windows import library"); return {}; }
      const auto linkFile = (plan.projectRoot / native_environment_path(*target.artifact)).lexically_normal();
      const auto file = windows ? (plan.projectRoot / native_environment_path(*declaration.file)).lexically_normal() : linkFile;
      if (windows)
      {
        const auto beforeImport = observations.sha256_file_identity_bounded(linkFile, libraryLimit);
        const auto imports = inspect_native_artifact(linkFile);
        const auto afterImport = sha256_file_bounded(linkFile, libraryLimit);
        if (!beforeImport || beforeImport != afterImport || !retain(plan, linkFile, *beforeImport, true) ||
            !native_artifact_target_issue(imports, platform).empty() || !imports.archive || imports.machines.empty() ||
            std::any_of(imports.machines.begin(), imports.machines.end(), [](const auto &machine) { return machine.format != NativeObjectFormat::coff; }) ||
            std::any_of(imports.coffImportLibraries.begin(), imports.coffImportLibraries.end(),
                [&](const auto &dll) { return runtime_key(dll, platform) != runtime_key(declaration.name, platform); }))
        { fail(name, "Windows import library contradicts its declared DLL or target architecture"); return {}; }
      }
      std::error_code error;
      const auto size = fs::file_size(file, error);
      if (error || size > libraryLimit || size > 256 * 1024 * 1024 - total)
      { fail(name, "imported runtime exceeds the readable 64 MiB/file or 256 MiB/closure limit"); return {}; }
      total += size;
      const auto before = observations.sha256_file_identity_bounded(file, libraryLimit);
      std::string diagnostic;
      const auto dynamic = before ? inspect_native_runtime(file, platform, diagnostic) : std::nullopt;
      // A fresh observation must not reuse evidence preceding binary inspection.
      const auto after = sha256_file_bounded(file, libraryLimit);
      if (!before || !after || before != after || !dynamic)
      { fail(name, "cannot verify shared import runtime metadata and content: " + diagnostic); return {}; }
      const auto identity = platform.operatingSystem == NativeOperatingSystem::macos ? "@rpath/" + declaration.name : declaration.name;
      if (!dynamic->sharedLibrary || (!windows && dynamic->name != identity &&
          !(platform.operatingSystem == NativeOperatingSystem::macos && dynamic->name == "@loader_path/" + declaration.name)))
      { fail(name, platform.operatingSystem == NativeOperatingSystem::linux_ || platform.operatingSystem == NativeOperatingSystem::android ?
          "shared ELF SONAME does not match its declared runtime name" : "shared image loader identity does not match its declared runtime name"); return {}; }
      for (const auto &search : dynamic->searchPaths)
        if (search != (platform.operatingSystem == NativeOperatingSystem::macos ? "@loader_path" : "$ORIGIN"))
        { fail(name, "shared import search paths must be absent or exactly relative to its loader directory"); return {}; }
      if (!retain(plan, file, *after, true))
      { fail(name, "cannot retain the verified shared import contents and locator"); return {}; }
      libraries.emplace(name, ImportedRuntimeLibrary{file, *after, declaration, *dynamic});
    }
    for (const auto &[name, library] : libraries)
    {
      std::set<std::string> provided;
      for (const auto &dependency : closure(name, targets))
        if (dependency != name)
        {
          const auto &target = *targets.at(dependency);
          if (target.kind == TargetKind::shared_library && !target.artifact)
          { fail(name, "shared import dependencies must be imported providers, not pending compiled targets"); return {}; }
          if (const auto imported = libraries.find(dependency); imported != libraries.end())
            provided.insert(runtime_key(imported->second.declaration.name, platform));
        }
      for (const auto &needed : library.dynamic.dependencies)
      {
        const auto key = dependency_key(needed, platform);
        const bool system = key && std::any_of(library.declaration.system.begin(), library.declaration.system.end(),
            [&](const auto &entry) { return runtime_key(entry, platform) == *key; });
        if (!key || (!provided.contains(*key) && !system) ||
            (platform.operatingSystem == NativeOperatingSystem::macos && needed.starts_with("/usr/lib/") && !system))
        { fail(name, "image dependency is absent from the declared runtime closure: " + needed); return {}; }
      }
    }
    return libraries;
  }
  fs::path prepare_imported_runtime(NativeBuildPlan &plan, const std::string &consumer,
      const ImportedRuntimeLibraries &libraries, const std::map<std::string, const NativeTarget *> &targets,
      bool retainSnapshot, const NativeSourcePlatform &platform)
  {
    if (libraries.empty()) return {};
    RuntimeBundle bundle;
    std::string material{"native-imported-runtime-v1\n"};
    for (const auto &name : closure(consumer, targets))
      if (const auto found = libraries.find(name); found != libraries.end())
      {
        const auto &library = found->second;
        bundle.libraries.emplace(library.declaration.name, library.source);
        bundle.expectedDigests.emplace(library.declaration.name, library.sha256);
      }
    if (bundle.libraries.empty()) return {};
    for (const auto &[name, sha] : bundle.expectedDigests)
      material += std::to_string(name.size()) + ":" + name + ":" + sha + "\n";
    bundle.fingerprint = sha256_hex(material);
    std::string diagnostic;
    if (!publish_runtime_bundle(plan.buildRoot, bundle, diagnostic))
    { plan.issues.push_back("imported runtime publication failed: " + diagnostic); return {}; }
    const auto directory = plan.buildRoot / ".vix-runtime" / bundle.fingerprint;
    NativeBuildPlan::RuntimeRequirement requirement;
    requirement.artifact = plan.buildRoot / native_artifact_names(*targets.at(consumer), *platform.operatingSystem).primary;
    if (platform.operatingSystem != NativeOperatingSystem::windows)
      requirement.searchPath = std::string{platform.operatingSystem == NativeOperatingSystem::macos ? "@loader_path/" : "$ORIGIN/"} +
          directory.lexically_relative(plan.buildRoot).generic_string();
    requirement.directory = directory;
    requirement.machinePlatform = platform;
    for (const auto &[name, source] : bundle.libraries)
    { (void)source; requirement.names.push_back(name); }
    plan.runtimeRequirements.push_back(std::move(requirement));
    for (const auto &[name, source] : bundle.libraries)
      if (!retain(plan, source, bundle.expectedDigests.at(name), retainSnapshot) ||
          !retain(plan, directory / name, bundle.expectedDigests.at(name), retainSnapshot))
      { plan.issues.push_back("imported runtime observations changed during planning"); return {}; }
    return directory;
  }
}
