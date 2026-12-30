#ifndef VIX_ENGINE_COMPILER_PROBE_INPUTS_HPP
#define VIX_ENGINE_COMPILER_PROBE_INPUTS_HPP
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/ObjectCache.hpp>
#include "NativePathBindings.hpp"
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace vix::engine::native::detail
{
  // The finite include closure actually reported by one compiler probe. This
  // does not enumerate an SDK or claim a hermetic compiler/runtime closure.
  struct CompilerProbeInputs
  {
    static constexpr std::size_t fileLimit = 1024, observationLimit = 2048, pathLimit = 4096;
    static constexpr std::uintmax_t fileBytes = 4 * 1024 * 1024, totalBytes = 32 * 1024 * 1024;
    std::map<std::filesystem::path, std::string> files, observations;

    bool capture_sysroot(const std::filesystem::path &root, InputFingerprintSession &inputs, bool sdkSettings)
    {
      namespace fs = std::filesystem;
      if (root.empty()) return true;
      std::size_t visits = 0;
      const auto visit = [&] { return ++visits <= 16384; };
      const auto record = [&](const fs::path &path, bool follow) {
        std::error_code error;
        const auto key = follow ? fs::weakly_canonical(path, error) : path;
        if (error || key.native().size() > pathLimit || observations.size() >= observationLimit) return false;
        const auto value = inputs.file_observation_identity(key, follow); if (!value) return false;
        const auto [old, inserted] = observations.emplace(key, *value);
        if (inserted || old->second == *value) return true;
        const bool previousFollow = !old->second.starts_with("native-file-binding-v1:");
        if (follow == previousFollow || inputs.file_observation_identity(key, previousFollow) != old->second) return false;
        if (follow) old->second = *value;
        return true;
      };
      std::string issue;
      if (!observe_native_path_bindings(root, record, visit, issue) || !record(root, true)) return false;
      if (!sdkSettings) return inputs.valid();
      // Driver-owned SDK configuration can affect builtins without appearing in
      // a preprocessor dependency report. Bind these finite configuration files;
      // this is not a recursive SDK inventory or a hermetic compiler closure.
      for (const auto *name : {"SDKSettings.json", "SDKSettings.plist"})
      {
        const auto path = root / name;
        if (!observe_native_path_bindings(path, record, visit, issue) || !record(path, true)) return false;
        std::error_code error; const auto status = fs::status(path, error);
        if (error == std::errc::no_such_file_or_directory || (!error && !fs::exists(status))) continue;
        if (error || !fs::is_regular_file(status) || files.size() >= fileLimit) return false;
        const auto hash = inputs.sha256_file_identity_bounded(path, fileBytes); if (!hash) return false;
        const auto [old, inserted] = files.emplace(path, *hash);
        if (!inserted && old->second != *hash) return false;
      }
      return inputs.valid();
    }

    bool matches(InputFingerprintSession &inputs) const
    {
      std::uintmax_t bytes = 0;
      for (const auto &[file, hash] : files)
      {
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error) || error) return false;
        const auto size = std::filesystem::file_size(file, error);
        if (error || size > fileBytes || size > totalBytes - bytes) return false;
        bytes += size;
        if (inputs.sha256_file_identity_bounded(file, fileBytes) != hash) return false;
      }
      for (const auto &[path, expected] : observations)
        if (inputs.file_observation_identity(path, !expected.starts_with("native-file-binding-v1:")) != expected) return false;
      return inputs.valid();
    }

    bool capture(const std::filesystem::path &report, std::string_view output,
        const std::filesystem::path &workingDirectory, InputFingerprintSession &inputs)
    {
      namespace fs = std::filesystem;
      const auto parsed = read_dependency_file(report);
      if (!parsed || parsed->target != "vix-toolchain-probe" || parsed->dependencies.size() > fileLimit) return false;
      std::vector<fs::path> roots{normalize_dependency_path(workingDirectory)};
      bool includes = false, searchComplete = false;
      for (std::size_t begin = 0; begin < output.size();)
      {
        const auto end = output.find('\n', begin);
        auto line = output.substr(begin, end == output.npos ? output.size() - begin : end - begin);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line == "#include <...> search starts here:" || line == "#include \"...\" search starts here:") includes = true;
        else if (line == "End of search list.") { searchComplete = includes; includes = false; }
        else if (includes && !line.empty() && line.front() == ' ')
        {
          line.remove_prefix(1);
          if (line.ends_with(" (framework directory)")) line.remove_suffix(std::string_view{" (framework directory)"}.size());
          if (line.size() > pathLimit || roots.size() >= 64) return false;
          const fs::path directory{std::u8string{line.begin(), line.end()}};
          auto root = normalize_dependency_path(directory.is_absolute() ? directory : workingDirectory / directory);
          // `.` and a trailing slash must denote the same directory while
          // walking candidate parents; neither is a distinct lookup scope.
          if (!root.has_filename() && root != root.root_path()) root = root.parent_path();
          roots.push_back(std::move(root));
        }
        if (end == output.npos) break;
        begin = end + 1;
      }
      if (!searchComplete || includes) return false;
      return capture_dependencies(parsed->dependencies, roots, workingDirectory, inputs);
    }

    // The same finite content/binding contract serves GNU dependency evidence
    // and MSVC sourceDependencies. Dialect-specific discovery supplies roots;
    // neither path recursively scans an SDK.
    bool capture_dependencies(const std::vector<std::filesystem::path> &dependencies,
        const std::vector<std::filesystem::path> &roots,
        const std::filesystem::path &workingDirectory, InputFingerprintSession &inputs)
    {
      namespace fs = std::filesystem;
      if (dependencies.size() > fileLimit || roots.empty() || roots.size() > 64) return false;
      std::size_t visits = 0;
      const auto visit = [&] { return ++visits <= 131072; };
      const auto observe = [&](const fs::path &path, bool follow = true) {
        if (!visit() || path.native().size() > pathLimit ||
            (!observations.contains(path) && observations.size() >= observationLimit)) return false;
        const auto value = inputs.file_observation_identity(path, follow);
        if (!value) return false;
        const auto [old, inserted] = observations.emplace(path, *value);
        if (!inserted && follow != !old->second.starts_with("native-file-binding-v1:"))
        {
          if (inputs.file_observation_identity(path, !old->second.starts_with("native-file-binding-v1:")) != old->second) return false;
          // A full observation already includes the link binding. Prefer it
          // if both contracts are requested for the same logical locator.
          if (follow) old->second = *value;
          return true;
        }
        return inserted || old->second == *value;
      };
      std::string bindingIssue;
      const auto bindings = [&](const fs::path &path) {
        return observe_native_path_bindings(path, [&](const fs::path &directory, bool follow) {
          std::error_code error;
          const auto selected = follow ? fs::weakly_canonical(directory, error) : directory;
          return !error && observe(selected, follow);
        }, visit, bindingIssue);
      };
      const auto observeDirectory = [&](fs::path directory) {
        // Missing search roots need the nearest existing ancestor too, so
        // creation/removal cannot disappear between two observations.
        for (;;)
        {
          if (!observe(directory)) return false;
          std::error_code error;
          if (fs::exists(directory, error) && !error) return true;
          if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory) return false;
          const auto parent = directory.parent_path();
          if (parent.empty() || parent == directory) return false;
          directory = parent;
        }
      };
      for (const auto &root : roots) if (!bindings(root) || !observeDirectory(root)) return false;
      std::uintmax_t bytes = 0;
      for (const auto &dependency : dependencies)
      {
        const auto file = normalize_dependency_path(dependency.is_absolute() ? dependency : workingDirectory / dependency);
        std::error_code error;
        if (!fs::is_regular_file(file, error) || error) return false;
        const auto size = fs::file_size(file, error);
        if (error || size > fileBytes || size > totalBytes - bytes) return false;
        bytes += size;
        const auto hash = inputs.sha256_file_identity_bounded(file, fileBytes);
        if (!hash || !bindings(file) || !observe(file) || !observeDirectory(file.parent_path())) return false;
        files.emplace(file, *hash);
        // Observe candidate parent directories for shadowing in earlier
        // search roots. This visits declared paths, never a recursive SDK tree.
        for (const auto &root : roots)
        {
          const auto relative = file.lexically_relative(root);
          if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") continue;
          for (const auto &candidateRoot : roots)
          {
            auto parent = (candidateRoot / relative).parent_path();
            for (;;)
            {
              if (!observeDirectory(parent)) return false;
              if (parent == candidateRoot) break;
              const auto next = parent.parent_path();
              if (next.empty() || next == parent) return false;
              parent = next;
            }
          }
        }
      }
      return inputs.valid();
    }
  };
}
#endif
