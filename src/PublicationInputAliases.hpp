#ifndef VIX_ENGINE_PUBLICATION_INPUT_ALIASES_HPP
#define VIX_ENGINE_PUBLICATION_INPUT_ALIASES_HPP

#include "NativeInputObservation.hpp"
#include <vix/engine/ObjectCache.hpp>
#include <map>
#include <cstdint>
#include <memory>
#include <set>
#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vix::engine::native::detail
{
  // An atomic replacement removes a link to the old output inode. A distinct
  // imported hardlink keeps its bytes, but its link count/change time changes.
  // Admit only that owned transition, after all tools and original input gates
  // have completed. This witness is operation-local, never a cache certificate.
  class PublicationInputAliases
  {
    using Observations = std::shared_ptr<const std::map<std::filesystem::path, std::string>>;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
#if defined(__linux__) || defined(__APPLE__)
    struct Lease
    {
      int descriptor{-1};
      ~Lease() { if (descriptor >= 0) ::close(descriptor); }
    };
#endif
    struct Entry
    {
      vix::engine::detail::NativeFileObservation before;
      std::string sha256, access, original, originalBinding, current, currentBinding;
      std::size_t removedLinks{0};
#if defined(__linux__) || defined(__APPLE__)
      std::shared_ptr<Lease> lease;
#endif
    };
    std::map<std::filesystem::path, Entry> entries_;

    static bool owned_link_transition(const Entry &entry,
        const vix::engine::detail::NativeFileObservation &after)
    {
      if (!entry.before.present || !after.present) return false;
      auto expected = entry.before;
#if defined(__linux__) || defined(__APPLE__)
      const auto adjust = [&](struct stat &value, const struct stat &actual) {
        if (!S_ISREG(value.st_mode) || static_cast<std::uintmax_t>(value.st_nlink) <= entry.removedLinks) return false;
        value.st_nlink -= static_cast<decltype(value.st_nlink)>(entry.removedLinks);
#if defined(__APPLE__)
        value.st_ctimespec = actual.st_ctimespec;
#else
        value.st_ctim = actual.st_ctim;
#endif
        return true;
      };
      if (!adjust(expected.target, after.target)) return false;
      if (S_ISREG(expected.link.st_mode) && !adjust(expected.link, after.link)) return false;
#else
      const auto adjust = [&](vix::engine::detail::WindowsInputFacts &value,
                              const vix::engine::detail::WindowsInputFacts &actual) {
        if (!value.exists || value.directory || value.reparse || value.links <= entry.removedLinks) return false;
        value.links -= static_cast<std::uint32_t>(entry.removedLinks);
        value.changed = actual.changed; value.usn = actual.usn;
        return true;
      };
      if (!adjust(expected.target, after.target)) return false;
      if (!expected.link.reparse && !adjust(expected.link, after.link)) return false;
#endif
      return vix::engine::detail::same_input_observation(expected, after);
    }
#endif
    bool verified_{false};

  public:
    bool capture(const std::set<std::filesystem::path> &imports,
        const std::set<std::filesystem::path> &outputs, std::string &diagnostic)
    {
      namespace fs = std::filesystem;
      verified_ = false;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      entries_.clear();
#endif
      if (imports.empty() || outputs.empty()) return true;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      InputFingerprintSession inputs;
      std::set<fs::path> candidates;
      for (const auto &path : imports)
      {
        std::error_code error;
        const auto canonical = fs::canonical(path, error);
        if (error) { diagnostic = "cannot observe imported publication input"; return false; }
        candidates.insert(path); candidates.insert(canonical);
      }
      for (const auto &path : candidates)
      {
        std::size_t removed = 0;
        for (const auto &output : outputs)
        {
          std::error_code error;
          if (!fs::is_regular_file(fs::symlink_status(output, error)) || error) continue;
          if (fs::equivalent(path, output, error) && !error) ++removed;
        }
        if (!removed) continue;
        if (entries_.size() >= 1024)
        { diagnostic = "native publication aliases exceed their 1024-file lease budget"; return false; }
#if defined(__linux__) || defined(__APPLE__)
        const auto lease = std::make_shared<Lease>();
        lease->descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        struct stat held{};
        if (lease->descriptor < 0 || ::fstat(lease->descriptor, &held) != 0)
        { diagnostic = "cannot retain imported publication inode"; return false; }
#endif
        const auto observed = vix::engine::detail::observe_input_file(path, true);
        const auto identity = inputs.file_observation_identity(path);
        const auto binding = inputs.file_observation_identity(path, false);
        const auto access = inputs.namespace_entry_identity(path);
        const auto hash = inputs.sha256_file_identity(path);
        const auto after = vix::engine::detail::observe_input_file(path);
        if (!observed || !after || !observed->present || !identity || !binding || !access || !hash ||
            !vix::engine::detail::same_input_observation(*observed, *after))
        { diagnostic = "imported publication alias changed before publication"; return false; }
#if defined(__linux__) || defined(__APPLE__)
        if (!vix::engine::detail::same_stat_observation(held, observed->target))
        { diagnostic = "imported publication inode binding changed"; return false; }
#endif
        Entry entry;
        entry.before = *observed; entry.sha256 = *hash; entry.access = *access;
        entry.original = *identity; entry.originalBinding = *binding; entry.removedLinks = removed;
#if defined(__linux__) || defined(__APPLE__)
        entry.lease = lease;
#endif
        entries_.emplace(path, std::move(entry));
      }
      return true;
#else
      diagnostic = "imported publication aliases require a supported observation backend";
      return false;
#endif
    }

    bool verify(std::string &diagnostic)
    {
      verified_ = false;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      InputFingerprintSession inputs;
      for (auto &[path, entry] : entries_)
      {
        const auto observed = vix::engine::detail::observe_input_file(path);
        const auto hash = inputs.sha256_file_identity(path);
        const auto access = inputs.namespace_entry_identity(path);
        const auto identity = inputs.file_observation_identity(path);
        const auto binding = inputs.file_observation_identity(path, false);
        const auto after = vix::engine::detail::observe_input_file(path);
        if (!observed || !after || !owned_link_transition(entry, *observed) ||
            !vix::engine::detail::same_input_observation(*observed, *after) ||
            !hash || *hash != entry.sha256 || !access || *access != entry.access || !identity || !binding)
        { diagnostic = "imported hardlink changed beyond its owned publication transition"; return false; }
        entry.current = *identity; entry.currentBinding = *binding;
      }
#endif
      verified_ = true; return true;
    }

    Observations translate(const Observations &original) const
    {
      if (!original || !verified_) return original;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      if (entries_.empty()) return original;
      std::optional<std::map<std::filesystem::path, std::string>> translated;
      for (const auto &[path, entry] : entries_)
        if (const auto found = original->find(path); found != original->end())
        {
          const auto *value = found->second == entry.original ? &entry.current :
              found->second == entry.originalBinding ? &entry.currentBinding : nullptr;
          if (value) { if (!translated) translated = *original; translated->at(path) = *value; }
        }
      if (translated) return std::make_shared<const std::map<std::filesystem::path, std::string>>(std::move(*translated));
#endif
      return original;
    }
  };
}

#endif
