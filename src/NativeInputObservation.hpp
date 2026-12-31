#ifndef VIX_ENGINE_NATIVE_INPUT_OBSERVATION_HPP
#define VIX_ENGINE_NATIVE_INPUT_OBSERVATION_HPP

#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <sstream>
#include <locale>
#include <cerrno>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/stat.h>
#endif
#include "WindowsInputFile.hpp"

namespace vix::engine::detail
{
  // The existing operation-scoped native witness shared by ObjectCache and
  // bootstrap verification. This is not a persistent content identity, a cache,
  // or a claim of a hermetic filesystem snapshot.
#if defined(__linux__) || defined(__APPLE__)
  struct NativeFileObservation
  {
    bool present{false};
    struct stat link{};
    struct stat target{};
  };

  inline std::optional<NativeFileObservation> observe_input_file(
      const std::filesystem::path &path, bool content = false)
  {
    (void)content;
    NativeFileObservation observation;
    if (::lstat(path.c_str(), &observation.link) != 0)
    {
      if (errno == ENOENT || errno == ENOTDIR)
        return observation;
      return std::nullopt;
    }
    if (S_ISREG(observation.link.st_mode))
      observation.target = observation.link;
    else if (S_ISLNK(observation.link.st_mode))
    {
      if (::stat(path.c_str(), &observation.target) != 0)
      {
        if (errno == ENOENT || errno == ENOTDIR)
          return observation;
        return std::nullopt;
      }
    }
    else
      return observation;
    observation.present = S_ISREG(observation.target.st_mode);
    return observation;
  }

  inline bool same_stat_observation(const struct stat &a,
                                    const struct stat &b)
  {
#if defined(__APPLE__)
    const auto &aModified = a.st_mtimespec;
    const auto &bModified = b.st_mtimespec;
    const auto &aChanged = a.st_ctimespec;
    const auto &bChanged = b.st_ctimespec;
#else
    const auto &aModified = a.st_mtim;
    const auto &bModified = b.st_mtim;
    const auto &aChanged = a.st_ctim;
    const auto &bChanged = b.st_ctim;
#endif
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino &&
           a.st_mode == b.st_mode && a.st_nlink == b.st_nlink &&
           a.st_size == b.st_size &&
           aModified.tv_sec == bModified.tv_sec &&
           aModified.tv_nsec == bModified.tv_nsec &&
           aChanged.tv_sec == bChanged.tv_sec &&
           aChanged.tv_nsec == bChanged.tv_nsec;
  }

  inline bool same_input_observation(const NativeFileObservation &a,
                                     const NativeFileObservation &b)
  {
    return a.present && b.present &&
           same_stat_observation(a.link, b.link) &&
           same_stat_observation(a.target, b.target);
  }
#elif defined(_WIN32)
  using NativeFileObservation = WindowsInputObservation;
  inline std::optional<NativeFileObservation> observe_input_file(const std::filesystem::path &path, bool content = false)
  { return observe_windows_input(path, content); }
  inline bool same_input_observation(const NativeFileObservation &left, const NativeFileObservation &right)
  { return same_windows_input(left, right); }
#endif

  inline std::optional<std::string> native_file_observation_identity(
      const std::filesystem::path &path, bool followTarget = true)
  {
#if defined(__linux__) || defined(__APPLE__)
    std::optional<NativeFileObservation> observed;
    if (followTarget) observed = observe_input_file(path);
    else
    {
      // A leaf binding witness must not stat a symlink target. In particular,
      // an unknown target may be cyclic, inaccessible or network-backed.
      NativeFileObservation binding;
      if (::lstat(path.c_str(), &binding.link) == 0) binding.present = true;
      else if (errno != ENOENT && errno != ENOTDIR) return std::nullopt;
      observed = binding;
    }
    if (!observed) return std::nullopt;
    const auto &facts = *observed;
    std::ostringstream record;
    record.imbue(std::locale::classic());
    record << (followTarget ? "native-file-observation-v1:" : "native-file-binding-v2:") << facts.present;
    const struct stat empty{};
    for (const auto *value : {&facts.link, followTarget ? &facts.target : &empty})
    {
#if defined(__APPLE__)
      const auto &modified = value->st_mtimespec;
      const auto &changed = value->st_ctimespec;
#else
      const auto &modified = value->st_mtim;
      const auto &changed = value->st_ctim;
#endif
      record << ':' << value->st_dev << ':' << value->st_ino << ':' << value->st_mode << ':' << value->st_nlink << ':' << value->st_size
             << ':' << modified.tv_sec << ':' << modified.tv_nsec << ':' << changed.tv_sec << ':' << changed.tv_nsec;
    }
    return record.str();
#elif defined(_WIN32)
    if (!followTarget)
    {
      const auto handle = windows_open_input(path, false, false);
      if (!handle)
      {
        if (!windows_missing_input(GetLastError())) return std::nullopt;
        return "native-file-binding-v2:windows:" + windows_input_facts_identity(WindowsInputFacts{});
      }
      const auto before = windows_input_facts(handle->value);
      if (!before) return std::nullopt;
      const auto after = windows_input_facts(handle->value);
      if (!after || *after != *before) return std::nullopt;
      return "native-file-binding-v2:windows:" + windows_input_facts_identity(*before);
    }
    const auto observed = observe_input_file(path);
    if (!observed) return std::nullopt;
    return std::string{"native-file-observation-v1:windows:"} +
        windows_input_facts_identity(observed->link) + ':' +
        windows_input_facts_identity(observed->target);
#else
    (void)path; (void)followTarget;
    return std::nullopt;
#endif
  }
}
#endif
