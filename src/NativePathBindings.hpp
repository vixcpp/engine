#ifndef VIX_ENGINE_NATIVE_PATH_BINDINGS_HPP
#define VIX_ENGINE_NATIVE_PATH_BINDINGS_HPP
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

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
      fs::path prefix;
      for (const auto &component : locator)
      {
        if (!visit()) return false;
        prefix /= component;
        std::error_code error;
        const auto status = fs::symlink_status(prefix, error);
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory ||
            (!error && !fs::exists(status)))
        { if (!prefix.parent_path().empty() && !record(prefix.parent_path(), true)) return false; break; }
        if (error) { issue = "cannot observe native include search-path binding"; return false; }
        if (!fs::is_symlink(status) || !aliases.insert(prefix).second) continue;
        if (aliases.size() > 256) { issue = "native include search path exceeds its alias observation budget"; return false; }
        if (!record(prefix, false) || !record(prefix.parent_path(), true)) return false;
        const auto target = fs::read_symlink(prefix, error);
        if (error) { issue = "cannot read native include search-path binding"; return false; }
        pending.push_back(target.is_absolute() ? target : prefix.parent_path() / target);
      }
    }
    return true;
  }
}
#endif
