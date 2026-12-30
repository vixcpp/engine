#ifndef VIX_ENGINE_NATIVE_PATH_BINDINGS_HPP
#define VIX_ENGINE_NATIVE_PATH_BINDINGS_HPP
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include "WindowsInputFile.hpp"
#endif

namespace vix::engine::native::detail
{
  // Shared alias traversal for compiler lookup and metadata probes. The
  // caller owns resource accounting and the lifetime of native observations.
  template<class Record, class Visit>
  bool observe_native_path_bindings(const std::filesystem::path &path,
      Record &&record, Visit &&visit, std::string &issue)
  {
    namespace fs = std::filesystem;
    std::vector<fs::path> pending{path};
    std::set<fs::path> aliases;
    while (!pending.empty())
    {
      auto locator = std::move(pending.back()); pending.pop_back();
      fs::path prefix = locator.root_path();
#ifdef _WIN32
      // A drive/UNC root is one locator. Do not query an intermediate "C:",
      // whose meaning depends on the process's ambient per-drive directory.
      // Keep its logical binding, including drive-map changes, uncanonicalized.
      if (!prefix.empty() && (!visit() || !record(prefix, false))) return false;
#endif
      for (const auto &component : locator.relative_path())
      {
        if (!visit()) return false;
        prefix /= component;
        std::error_code error;
        const auto status = fs::symlink_status(prefix, error);
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory ||
            (!error && !fs::exists(status)))
        { if (!prefix.parent_path().empty() && !record(prefix.parent_path(), true)) return false; break; }
        if (error) { issue = "cannot observe native include search-path binding"; return false; }
        bool reparse = fs::is_symlink(status);
#ifdef _WIN32
        if (!reparse)
        {
          const auto attributes = GetFileAttributesW(prefix.c_str());
          if (attributes == INVALID_FILE_ATTRIBUTES)
          { issue = "cannot observe Windows native path attributes"; return false; }
          reparse = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        }
#endif
        if (!reparse || !aliases.insert(prefix).second) continue;
        if (aliases.size() > 256) { issue = "native include search path exceeds its alias observation budget"; return false; }
        if (!record(prefix, false) || !record(prefix.parent_path(), true)) return false;
        // Standard libraries may expose junctions as directories rather than
        // symlinks. Their literal lookup target and mode are already witnessed by
        // record(prefix, false); canonical resolves the actual mount target.
        const auto target = fs::is_symlink(status) ? fs::read_symlink(prefix, error) : fs::canonical(prefix, error);
        if (error) { issue = "cannot read native include search-path binding"; return false; }
        pending.push_back(target.is_absolute() ? target : prefix.parent_path() / target);
      }
    }
    return true;
  }
}
#endif
