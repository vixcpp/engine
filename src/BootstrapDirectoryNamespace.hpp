#ifndef VIX_ENGINE_BOOTSTRAP_DIRECTORY_NAMESPACE_HPP
#define VIX_ENGINE_BOOTSTRAP_DIRECTORY_NAMESPACE_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/ContentHash.hpp>
#include "WindowsInputFile.hpp"
#include <algorithm>
#include <type_traits>

namespace vix::engine::bootstrap::namespace_observation
{
  struct Child
  {
    std::filesystem::path name;
    std::filesystem::file_type type;
    bool reparse{false};
  };

  // One bounded traversal supplies the existing structural identity and,
  // optionally, child directory/alias names for local lookup-namespace walks.
  template<class Lookup = std::nullptr_t, class Witness = std::nullptr_t>
  inline std::optional<std::string> observe(const std::filesystem::path &directory,
      DirectoryBudget &budget, std::vector<Child> *children = nullptr,
      Lookup access = nullptr, std::string *lookupIdentity = nullptr, Witness witness = nullptr)
  {
    std::error_code error;
    std::vector<std::string> names;
    std::vector<std::string> lookupNames;
    std::size_t bytes = 0;
    std::filesystem::directory_iterator iterator(directory, error), end;
    if (error) return std::nullopt;
    for (; iterator != end; iterator.increment(error))
    {
      if (error || names.size() == maximum_entries) return std::nullopt;
      const auto filename = iterator->path().filename();
      const auto name = path_to_utf8(filename);
      if (name == ".git" || name == ".vix") continue;
      if (budget.entries == 0) return std::nullopt;
      --budget.entries;
      const auto type = iterator->symlink_status(error).type();
      if (error) return std::nullopt;
      const auto role = type == std::filesystem::file_type::regular ? 'f' : type == std::filesystem::file_type::directory ? 'd' :
          type == std::filesystem::file_type::symlink ? 'l' : 'x';
      // Descendant writes must not invalidate a directory merely listed in
      // its parent (notably /tmp in a negative root lookup). Actual searched
      // directories receive their own operation witness in the caller.
      bool contentWitness = type == std::filesystem::file_type::regular;
      if (type == std::filesystem::file_type::symlink)
      {
        const auto targetType = iterator->status(error).type();
        if (error == std::errc::no_such_file_or_directory) error.clear();
        if (error) return std::nullopt;
        contentWitness = targetType == std::filesystem::file_type::regular;
      }
      contentWitness = contentWitness && directory != directory.root_path();
      if constexpr (!std::is_same_v<Witness, std::nullptr_t>)
        if (contentWitness) witness(iterator->path());
      auto entry = std::to_string(name.size()) + ":" + name + ":" + role;
      bool reparse = type == std::filesystem::file_type::symlink;
      if (reparse)
      {
        const auto target = std::filesystem::read_symlink(iterator->path(), error);
        if (error) return std::nullopt;
        entry += ":" + path_to_utf8(target);
      }
#ifdef _WIN32
      else
      {
        const auto attributes = GetFileAttributesW(iterator->path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) return std::nullopt;
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
          // Junctions can appear as ordinary directories to the standard
          // library. Their lookup target must still participate in validity.
          const auto observed = vix::engine::detail::observe_windows_input(iterator->path(), false);
          if (!observed || !observed->link.reparse || observed->link.reparseLookupIdentity.empty()) return std::nullopt;
          entry += ":reparse:" + observed->link.reparseLookupIdentity;
          reparse = true;
        }
      }
#endif
      if (children && (type == std::filesystem::file_type::directory || reparse))
        children->push_back({filename, type, reparse});
      if constexpr (!std::is_same_v<Lookup, std::nullptr_t>)
      {
        const auto permissions = access(iterator->path());
        if (!lookupIdentity || !permissions) return std::nullopt;
        const auto lookup = entry + ':' + *permissions;
        if (lookup.size() > budget.bytes) return std::nullopt;
        budget.bytes -= lookup.size(); lookupNames.push_back(lookup);
      }
      if constexpr (!std::is_same_v<Witness, std::nullptr_t>)
        if (contentWitness) witness(iterator->path());
      if (entry.size() > maximum_plan_bytes - bytes || entry.size() > budget.bytes) return std::nullopt;
      budget.bytes -= entry.size();
      bytes += entry.size(); names.push_back(std::move(entry));
    }
    if (error) return std::nullopt;
    std::sort(names.begin(), names.end());
    std::string content;
    for (const auto &name : names) { content += std::to_string(name.size()); content += ':'; content += name; }
    if constexpr (!std::is_same_v<Lookup, std::nullptr_t>)
    {
      const auto ownAccess = access(directory);
      if (!lookupIdentity || !ownAccess) return std::nullopt;
      std::sort(lookupNames.begin(), lookupNames.end());
      std::string lookup = *ownAccess;
      for (const auto &name : lookupNames) { lookup += std::to_string(name.size()); lookup += ':'; lookup += name; }
      *lookupIdentity = sha256_hex(lookup);
    }
    return sha256_hex(content);
  }
}
#endif
