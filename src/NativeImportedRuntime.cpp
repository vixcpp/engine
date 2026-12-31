#include "NativeImportedRuntime.hpp"
#include <vix/engine/detail/NativeObservationIdentity.hpp>
#include "NativeArtifactNaming.hpp"
#include "NativeCompileCommand.hpp"
#include "NativePathBindings.hpp"
#include "AndroidSdkLayout.hpp"
#include "NativeEnvironmentValue.hpp"
#include "NativeRuntimeNames.hpp"
#include <vix/engine/NativePreparedLibrary.hpp>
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
    constexpr std::uintmax_t linkLibraryLimit = 256 * 1024 * 1024;
    constexpr std::uintmax_t linkClosureLimit = 1024ull * 1024 * 1024;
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
        bool snapshot, std::uintmax_t maximumBytes = libraryLimit)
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
      else plan.configurationInputs.push_back({file, sha, false, {}, resolved, {}, maximumBytes});
      if (snapshot)
      {
        const auto found = std::find_if(plan.inputSnapshot.configurationInputs.begin(), plan.inputSnapshot.configurationInputs.end(),
            [&](const auto &input) { return input.path == file; });
        if (found == plan.inputSnapshot.configurationInputs.end())
          plan.inputSnapshot.configurationInputs.push_back({file, sha, false, {}, resolved, {}, maximumBytes});
        else if (found->sha256 != sha || found->resolvedPathAtLoad != resolved) return false;
      }
      return true;
    }
  }
  bool append_sdk_runtime_targets(NativeBuildPlan &plan,
      std::map<std::string, NativeTarget> &runtimeTargets, std::set<std::string> &sdkProviders,
      NativeBuildRole role, InputFingerprintSession &observations, const NativeSourcePlatform &platform)
  {
    if (!plan.sdkUsage) return true;
    const auto &usage = *plan.sdkUsage;
    if (usage.components.size() > 256 || usage.managedLibraries.size() > 256)
    { plan.issues.push_back("resolved SDK closure exceeds 256 components or managed libraries"); return false; }
    for (const auto &[name, runtime] : usage.managedRuntimes)
    { (void)runtime; if (!usage.managedLibraries.contains(name)) { plan.issues.push_back("resolved SDK runtime has no link provider: " + name); return false; } }
    std::set<std::string> selectedComponents;
    std::vector<std::string> pending;
    for (const auto &[name, target] : runtimeTargets)
    { (void)name; for (const auto &requirement : target.sdkRequirements) pending.push_back(requirement.component); }
    bool needsManaged = false;
    while (!pending.empty())
    {
      const auto name = std::move(pending.back()); pending.pop_back();
      if (!selectedComponents.insert(name).second) continue;
      const auto &component = usage.components.at(name);
      pending.insert(pending.end(), component.requiresComponents.begin(), component.requiresComponents.end());
      needsManaged = needsManaged || !component.managedRequirements.empty();
    }
    std::uintmax_t bytes = 0, imageBytes = 0;
    const auto key = [](bool managed, const std::string &name) { return std::string{managed ? "@sdk-managed:" : "@sdk-component:"} + name; };
    const auto fail = [&](const std::string &message) { plan.issues.push_back("resolved SDK runtime: " + message); return false; };
    const auto add = [&](bool managed, const std::string &name, const fs::path &library,
        const std::optional<NativeSdkRuntime> &runtime, bool shared) {
      const auto id = key(managed, name);
      if (runtimeTargets.contains(id)) return fail("internal provider name collides with a native target: " + id);
      NativeTarget node; node.name = id; node.artifactRole = role;
      node.kind = library.empty() ? TargetKind::interface_library : shared ? TargetKind::shared_library : TargetKind::static_library;
      if (!library.empty())
      {
        if (!library.is_absolute()) return fail("library locator must be absolute: " + name);
        const auto inputMaximum = shared && platform.operatingSystem != NativeOperatingSystem::windows ? libraryLimit : linkLibraryLimit;
        std::error_code sizeError; const auto size = fs::file_size(library, sizeError);
        if (sizeError || size > inputMaximum)
          return fail(std::string{inputMaximum == libraryLimit ? "runtime image exceeds the 64 MiB/file budget: " :
              "link library exceeds the 256 MiB/file budget: "} + name);
        if (size > linkClosureLimit - bytes) return fail("link libraries exceed the 1 GiB/closure budget: " + name);
        bytes += size;
        const auto before = observations.sha256_file_identity_bounded(library, inputMaximum);
        const auto info = inspect_native_artifact(library);
        const auto after = sha256_file_bounded(library, inputMaximum);
        if (!before || before != after || !native_artifact_target_issue(info, platform).empty() ||
            (!shared && !info.archive) || !retain(plan, library, *before, true, inputMaximum))
          return fail("library content or target machine cannot be verified: " + name);
        if (managed && usage.managedLibraryDigests.at(name) != *before)
          return fail("managed link library changed: " + name);
        node.artifact = native_command_path(library);
      }
      if (shared)
      {
        if (!runtime || runtime->name.empty() || runtime->name == "." || runtime->name == ".." ||
            runtime->name.size() > 255 || runtime->name.find_first_of("/\\:") != std::string::npos ||
            std::any_of(runtime->name.begin(), runtime->name.end(), [](unsigned char byte) { return byte < 32 || byte == 127; }) ||
            !runtime->file.is_absolute())
          return fail("shared library requires a safe runtime identity and absolute image locator: " + name);
        std::error_code sizeError; const auto imageSize = fs::file_size(runtime->file, sizeError);
        if (sizeError || imageSize > libraryLimit || imageSize > 256 * 1024 * 1024 - imageBytes)
          return fail("runtime image exceeds the 64 MiB/file or 256 MiB/closure budget: " + name);
        imageBytes += imageSize;
        const auto digest = sha256_file_bounded(runtime->file, libraryLimit);
        if (!digest || *digest != runtime->sha256 || !retain(plan, runtime->file, *digest, true)) return fail("runtime image differs from its expected content: " + name);
        const bool windows = platform.operatingSystem == NativeOperatingSystem::windows;
        if (!windows && runtime->file != library) return fail("only Windows separates the import library from its runtime image: " + name);
        node.runtime = NativeImportedRuntime{runtime->name, {}, windows ? std::optional{native_command_path(runtime->file)} : std::nullopt};
      }
      else if (runtime) return fail("static or interface library cannot declare a shared runtime: " + name);
      sdkProviders.insert(id); runtimeTargets.emplace(id, std::move(node)); return true;
    };
    for (const auto &[name, library] : usage.managedLibraries)
    {
      if (!needsManaged) break;
      std::optional<NativeSdkRuntime> runtime;
      if (const auto declared = usage.managedRuntimes.find(name); declared != usage.managedRuntimes.end()) runtime = declared->second;
      if (const auto legacy = usage.managedRuntimeNames.find(name); legacy != usage.managedRuntimeNames.end())
      {
        if (runtime && runtime->name != legacy->second) return fail("runtime identity contradicts legacy provider facts: " + name);
        if (!runtime)
        {
          if (platform.operatingSystem == NativeOperatingSystem::windows) return fail("Windows runtime requires an explicit DLL image: " + name);
          runtime = NativeSdkRuntime{library, legacy->second, usage.managedLibraryDigests.at(name)};
        }
      }
      if (!add(true, name, library, runtime, runtime.has_value())) return false;
    }
    for (const auto &[name, component] : usage.components)
    {
      if (!selectedComponents.contains(name)) continue;
      if (component.kind == "interface" && !component.library.empty()) return fail("interface component declares a compiled artifact: " + name);
      auto runtime = component.runtime;
      if (component.kind == "shared" && !runtime && !usage.targetPlatform.operatingSystem &&
          platform.operatingSystem != NativeOperatingSystem::windows)
      {
        // Legacy host providers used the shared link operand as their image.
        // Preserve that contract without inventing a Windows DLL locator.
        std::string issue; const auto image = inspect_native_runtime(component.library, platform, issue);
        const auto hash = sha256_file_bounded(component.library, libraryLimit);
        if (image && image->name && hash)
        {
          auto loader = *image->name;
          if (platform.operatingSystem == NativeOperatingSystem::macos)
            for (const auto prefix : {"@rpath/", "@loader_path/"})
              if (loader.starts_with(prefix)) { loader.erase(0, std::char_traits<char>::length(prefix)); break; }
          runtime = NativeSdkRuntime{component.library, loader, *hash};
        }
      }
      if (!add(false, name, component.library, runtime, component.kind == "shared")) return false;
      auto &node = runtimeTargets.at(key(false, name));
      for (const auto &required : component.requiresComponents) node.uses.push_back({UsageVisibility::private_, key(false, required)});
      for (const auto &managed : component.managedRequirements) node.uses.push_back({UsageVisibility::private_, key(true, managed)});
    }
    // The legacy managed contract supplies one closed, resolved set rather than
    // per-library edges. It permits only that supplied set, never host lookup.
    for (const auto &[name, library] : usage.managedLibraries)
    {
      (void)library;
      if (!needsManaged) break;
      auto &node = runtimeTargets.at(key(true, name));
      for (const auto &[other, path] : usage.managedLibraries)
      { (void)path; if (name != other) node.uses.push_back({UsageVisibility::private_, key(true, other)}); }
    }
    for (auto &[name, target] : runtimeTargets)
    {
      if (sdkProviders.contains(name)) continue;
      for (const auto &requirement : target.sdkRequirements)
        target.uses.push_back({UsageVisibility::private_, key(false, requirement.component)});
    }
    return true;
  }
  ImportedRuntimeLibraries inspect_imported_runtimes(NativeBuildPlan &plan,
      const std::map<std::string, const NativeTarget *> &targets,
      const std::set<std::string> &selected, NativeBuildRole role,
      InputFingerprintSession &observations, const NativeSourcePlatform &platform,
      const NativeToolchainIdentity *toolchain, std::map<fs::path, std::string> &toolObservations, const std::set<std::string> &sdkProviders,
      const std::map<std::string, std::shared_ptr<const NativePreparedLibrary>> &prepared)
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
        const bool previousFollow = !vix::engine::detail::is_native_file_binding_identity(old->second);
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
      auto declaration = *target.runtime;
      if (sdkPlatformRuntime(declaration.name))
      { fail(name, "an imported provider cannot replace a platform runtime"); return {}; }
      for (const auto &system : declaration.system)
        if (!sdkPlatformRuntime(system))
        { fail(name, "unsupported platform runtime dependency: " + system + (sdkIssue.empty() ? "" : ": " + sdkIssue)); return {}; }
      const auto [owner, unique] = names.emplace(runtime_key(declaration.name, platform), name);
      if (!unique)
      { fail(name, "runtime loader name conflicts with provider " + owner->second); return {}; }
      for (const auto &other : selected)
      {
        const auto &local = *targets.at(other);
        if (!native_target_is_imported(local) && local.kind == TargetKind::shared_library &&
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
        const auto beforeImport = observations.sha256_file_identity_bounded(linkFile, linkLibraryLimit);
        const auto imports = inspect_native_artifact(linkFile);
        const auto afterImport = sha256_file_bounded(linkFile, linkLibraryLimit);
        if (!beforeImport || beforeImport != afterImport || !retain(plan, linkFile, *beforeImport, true, linkLibraryLimit) ||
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
      if (sdkProviders.contains(name))
        for (const auto &needed : dynamic->dependencies)
          if (const auto key = dependency_key(needed, platform); key && sdkPlatformRuntime(*key))
            declaration.system.push_back(*key);
      const auto producer = prepared.find(name);
      const std::set<std::string> noAliases;
      const auto &aliases = producer == prepared.end() ? noAliases : producer->second->data().runtimeDirectoryAliases;
      const std::string origin = platform.operatingSystem == NativeOperatingSystem::macos ? "@loader_path" : "$ORIGIN";
      for (const auto &search : dynamic->searchPaths)
      {
        if (producer == prepared.end())
        {
          if (search != origin)
          { fail(name, "shared import search paths must be absent or exactly relative to its loader directory"); return {}; }
          continue;
        }
        std::size_t begin = 0;
        do
        {
          const auto end = platform.operatingSystem == NativeOperatingSystem::macos ? std::string::npos : search.find(':', begin);
          const auto part = search.substr(begin, end == std::string::npos ? end : end - begin);
          const auto prefix = origin + "/.vix-runtime/";
          const bool owned = producer != prepared.end() && part.starts_with(prefix) && aliases.contains(part.substr(prefix.size()));
          if (part != origin && !owned)
          {
            fail(name, "prepared shared library contains an unowned runtime search path");
            return {};
          }
          if (end == std::string::npos) break;
          begin = end + 1;
        } while (begin <= search.size());
      }
      if (!retain(plan, file, *after, true))
      { fail(name, "cannot retain the verified shared import contents and locator"); return {}; }
      libraries.emplace(name, ImportedRuntimeLibrary{file, *after, declaration, *dynamic, aliases});
    }
    for (const auto &[name, library] : libraries)
    {
      std::set<std::string> provided;
      for (const auto &dependency : closure(name, targets))
        if (dependency != name)
        {
          const auto &target = *targets.at(dependency);
          if (target.kind == TargetKind::shared_library && !native_target_is_imported(target))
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
        bundle.directoryAliases.insert(library.directoryAliases.begin(), library.directoryAliases.end());
      }
    if (bundle.libraries.empty()) return {};
    for (const auto &[name, sha] : bundle.expectedDigests)
      material += std::to_string(name.size()) + ":" + name + ":" + sha + "\n";
    for (const auto &alias : bundle.directoryAliases) material += "directory-alias=" + alias + "\n";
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
    requirement.expectedDigests = bundle.expectedDigests;
    requirement.directoryAliases = bundle.directoryAliases;
    for (const auto &[name, source] : bundle.libraries)
    { (void)source; requirement.names.push_back(name); }
    plan.runtimeRequirements.push_back(std::move(requirement));
    if (!bundle.directoryAliases.empty())
    {
      // Reuse configuration-file locator observations to bind the complete
      // parent chain of every directory alias. A literal ".." alone would
      // still match after its parent was redirected to a different bundle.
      const auto receipt = directory / ".vix-runtime-receipt.json";
      std::error_code error; const auto resolved = fs::canonical(receipt, error);
      const auto digest = sha256_file_bounded(receipt, 8192);
      if (error || !digest)
      { plan.issues.push_back("cannot observe owned runtime directory alias receipt"); return {}; }
      for (const auto &alias : bundle.directoryAliases)
      {
        const auto path = directory / ".vix-runtime" / alias;
        plan.inputSnapshot.artifactAliases.emplace(path, fs::path{".."});
        const auto locator = path / ".vix-runtime-receipt.json";
        const auto previous = std::find_if(plan.configurationInputs.begin(), plan.configurationInputs.end(),
            [&](const auto &input) { return input.path == locator; });
        if (previous == plan.configurationInputs.end())
          plan.configurationInputs.push_back({locator, *digest, false, {}, resolved, {}, 8192});
        else if (previous->sha256 != *digest || previous->resolvedPathAtLoad != resolved)
        { plan.issues.push_back("owned runtime directory alias receipt changed during planning"); return {}; }
      }
    }
    for (const auto &[name, source] : bundle.libraries)
      if (!retain(plan, source, bundle.expectedDigests.at(name), retainSnapshot) ||
          !retain(plan, directory / name, bundle.expectedDigests.at(name), retainSnapshot))
      { plan.issues.push_back("imported runtime observations changed during planning"); return {}; }
    return directory;
  }
}
