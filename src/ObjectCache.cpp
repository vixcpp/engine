/**
 *
 *  @file ObjectCache.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2026, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 *  Object file cache
 *
 */

#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/GetNative.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <system_error>
#include <utility>

#if defined(__linux__) || defined(__APPLE__)
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <vix/engine/DependencyFile.hpp>

#include "InputFingerprintMetrics.hpp"
#include "ArtifactDirectoryLock.hpp"
#include "FileReplacement.hpp"
#include "ContentHashStream.hpp"
#include "WindowsInputFile.hpp"
#include "WindowsNamespace.hpp"

namespace vix::engine
{
  namespace
  {
    static constexpr std::uint64_t FNV_OFFSET = 1469598103934665603ull;
    static constexpr std::uint64_t FNV_PRIME = 1099511628211ull;

    static fs::path global_object_cache_root()
    {
#ifdef _WIN32
      const auto home = vix::env::get_native("USERPROFILE");
#else
      const auto home = vix::env::get_native("HOME");
#endif

      if (home && !home.value().empty())
        return fs::path(home.value()) / ".vix" / "cache" / "objects";

      return fs::current_path() / ".vix" / "cache" / "objects";
    }

    static std::uint64_t fnv_mix(
        std::uint64_t h,
        const void *data,
        std::size_t len)
    {
      const auto *p = static_cast<const unsigned char *>(data);

      for (std::size_t i = 0; i < len; ++i)
      {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= FNV_PRIME;
      }

      return h;
    }

    static std::uint64_t fnv_mix_string(
        std::uint64_t h,
        const std::string &value)
    {
      return fnv_mix(h, value.data(), value.size());
    }

    static std::string hex64(std::uint64_t value)
    {
      static constexpr char digits[] = "0123456789abcdef";

      std::string out(16, '0');

      for (int i = 15; i >= 0; --i)
      {
        out[static_cast<std::size_t>(i)] = digits[value & 0x0f];
        value >>= 4;
      }

      return out;
    }

    static std::uint64_t now_unix_ms()
    {
      using namespace std::chrono;

      return static_cast<std::uint64_t>(
          duration_cast<milliseconds>(
              system_clock::now().time_since_epoch())
              .count());
    }

    static std::uint64_t file_size_or_zero(const fs::path &path)
    {
      VIX_INPUT_COUNT(fileSizeChecks);
      std::error_code ec;
      const auto size = fs::file_size(path, ec);

      if (ec)
        return 0;

      return static_cast<std::uint64_t>(size);
    }

    static bool file_exists(const fs::path &path)
    {
      VIX_INPUT_COUNT(fileExistenceChecks);
      std::error_code ec;
      return fs::exists(path, ec) && fs::is_regular_file(path, ec);
    }

    static bool dir_exists(const fs::path &path)
    {
      std::error_code ec;
      return fs::exists(path, ec) && fs::is_directory(path, ec);
    }

    static bool ensure_dir(const fs::path &path)
    {
      std::error_code ec;

      if (path.empty())
        return false;

      if (dir_exists(path))
        return true;

      return fs::create_directories(path, ec) || dir_exists(path);
    }

    static std::string normalize_path_string(const fs::path &path)
    {
      const auto bytes = normalize_dependency_path(path).generic_u8string();
      return {bytes.begin(), bytes.end()};
    }
    static std::string cache_path_text(const fs::path &path)
    { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }

    static std::string json_escape(const std::string &value)
    {
      std::string out;
      out.reserve(value.size() + 16);

      for (char c : value)
      {
        switch (c)
        {
        case '\\':
          out += "\\\\";
          break;
        case '"':
          out += "\\\"";
          break;
        case '\n':
          out += "\\n";
          break;
        case '\r':
          out += "\\r";
          break;
        case '\t':
          out += "\\t";
          break;
        default:
          out.push_back(c);
          break;
        }
      }

      return out;
    }

    static std::string extract_json_string(
        const std::string &content,
        const std::string &key)
    {
      const std::string pattern = "\"" + key + "\"";
      const auto keyPos = content.find(pattern);
      if (keyPos == std::string::npos)
        return "";

      const auto colonPos = content.find(':', keyPos + pattern.size());
      if (colonPos == std::string::npos)
        return "";

      const auto firstQuote = content.find('"', colonPos + 1);
      if (firstQuote == std::string::npos)
        return "";

      std::string out;
      out.reserve(64);

      bool escaped = false;

      for (std::size_t i = firstQuote + 1; i < content.size(); ++i)
      {
        const char c = content[i];

        if (escaped)
        {
          switch (c)
          {
          case 'n':
            out.push_back('\n');
            break;
          case 'r':
            out.push_back('\r');
            break;
          case 't':
            out.push_back('\t');
            break;
          case '\\':
            out.push_back('\\');
            break;
          case '"':
            out.push_back('"');
            break;
          default:
            out.push_back(c);
            break;
          }

          escaped = false;
          continue;
        }

        if (c == '\\')
        {
          escaped = true;
          continue;
        }

        if (c == '"')
          return out;

        out.push_back(c);
      }

      return "";
    }

    static std::uint64_t extract_json_u64(
        const std::string &content,
        const std::string &key)
    {
      const std::string value = extract_json_string(content, key);

      if (value.empty())
        return 0;

      try
      {
        std::size_t pos = 0;
        const auto parsed = std::stoull(value, &pos, 10);

        if (pos != value.size())
          return 0;

        return static_cast<std::uint64_t>(parsed);
      }
      catch (...)
      {
        return 0;
      }
    }

    static std::string read_text_file_or_empty(const fs::path &path)
    {
      std::ifstream in(path, std::ios::binary);
      if (!in)
        return {};

      std::ostringstream out;
      out << in.rdbuf();
      return out.str();
    }

    static std::optional<fs::path> make_staging_dir(const fs::path &parent)
    {
      static std::atomic<std::uint64_t> sequence{0};
      for (int attempt = 0; attempt < 32; ++attempt)
      {
        const auto tick = std::chrono::steady_clock::now()
                              .time_since_epoch().count();
        const fs::path staging = parent /
            (".vix-cache-tmp-" + std::to_string(tick) + "-" +
             std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)));
        std::error_code ec;
        if (fs::create_directory(staging, ec))
          return staging;
        if (ec != std::errc::file_exists)
          return std::nullopt;
      }
      return std::nullopt;
    }

    static bool replace_staged_file(const fs::path &staged,
                                    const fs::path &destination)
    {
      std::error_code ec;
      return detail::replace_file(staged, destination, ec);
    }

    static bool write_text_file_atomic(
        const fs::path &path,
        const std::string &content)
    {
      const fs::path parent = path.parent_path();

      if (!parent.empty() && !ensure_dir(parent))
        return false;

      const auto staging = make_staging_dir(parent);
      if (!staging)
        return false;
      const fs::path tmp = *staging / "payload";

      bool written = false;
      {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (out)
        {
          out << content;
          written = bool(out);
        }
      }
      std::error_code ec;
      const bool published = written && replace_staged_file(tmp, path);
      fs::remove_all(*staging, ec);
      return published;
    }

    static std::optional<std::uint64_t> hash_file_content(const fs::path &path,
        std::uintmax_t maxBytes = std::numeric_limits<std::uintmax_t>::max());
    static std::optional<std::uint64_t> hash_stream_content(std::istream &input, std::uintmax_t maxBytes);

    static bool copy_file_replace(
        const fs::path &from,
        const fs::path &to,
        const std::string &expectedHash = {},
        std::string *copiedHash = nullptr)
    {
      if (!file_exists(from))
        return false;

      const fs::path parent = to.parent_path();

      if (!parent.empty() && !ensure_dir(parent))
        return false;

      const auto staging = make_staging_dir(parent);
      if (!staging)
        return false;
      const fs::path tmp = *staging / "payload";
      std::error_code ec;
      const bool copied = fs::copy_file(from, tmp, ec);
      // Verify the bytes in our private staging file before replacing any
      // valid destination. A cache key alone does not attest stored payloads.
      const auto hash = copied ? hash_file_content(tmp) : std::nullopt;
      const bool verified = hash && (expectedHash.empty() || hex64(*hash) == expectedHash);
      const bool published = verified && replace_staged_file(tmp, to);
      if (published && copiedHash) *copiedHash = hex64(*hash);
      ec.clear();
      fs::remove_all(*staging, ec);
      return published;
    }

    static bool same_file_contents(const fs::path &left, const fs::path &right,
                                   std::uint64_t *rightHash = nullptr)
    {
      VIX_INPUT_COUNT(objectComparisons);
      VIX_INPUT_TIMER(objectComparisonNs);
      std::error_code ec;
      if (fs::is_symlink(right, ec) || ec ||
          fs::hard_link_count(right, ec) != 1 || ec)
        return false;
      if (!fs::is_regular_file(left, ec) || ec ||
          !fs::is_regular_file(right, ec) || ec)
        return false;
      const auto size = fs::file_size(left, ec);
      if (ec || fs::file_size(right, ec) != size || ec)
        return false;

      std::ifstream a(left, std::ios::binary);
      std::ifstream b(right, std::ios::binary);
      if (!a || !b)
        return false;
      std::array<char, 64 * 1024> first{}, second{};
      std::uintmax_t remaining = size;
      std::uint64_t hash = FNV_OFFSET;
      while (remaining > 0)
      {
        const auto count = static_cast<std::streamsize>(
            std::min<std::uintmax_t>(remaining, first.size()));
        a.read(first.data(), count);
        b.read(second.data(), count);
        if (a.gcount() != count || b.gcount() != count ||
            std::memcmp(first.data(), second.data(),
                        static_cast<std::size_t>(count)) != 0)
          return false;
        if (rightHash)
          hash = fnv_mix(hash, second.data(), static_cast<std::size_t>(count));
        VIX_INPUT_ADD(objectComparisonBytes, static_cast<std::uint64_t>(count) * 2);
        remaining -= static_cast<std::uintmax_t>(count);
      }
      if (rightHash)
        *rightHash = hash;
      return true;
    }

    static std::optional<std::uint64_t> hash_file_content(const fs::path &path, std::uintmax_t maxBytes)
    {
      VIX_INPUT_COUNT(fileHashRequests);
      VIX_INPUT_FILE(path);
      VIX_INPUT_TIMER(fileHashNs);
#ifdef _WIN32
      const auto before = detail::observe_windows_input(path, true);
      if (!before || !before->present || before->target.size > maxBytes) return std::nullopt;
      try
      {
        detail::WindowsInputStream input{before->lease};
        const auto hash = hash_stream_content(input.stream, maxBytes);
        const auto after = detail::observe_windows_input(path, true);
        if (!hash || !after || !detail::same_windows_input(*before, *after)) return std::nullopt;
        return hash;
      }
      catch (const std::ios_base::failure &) { return std::nullopt; }
#else
      std::ifstream in(path, std::ios::binary);

      if (!in)
        return std::nullopt;
      return hash_stream_content(in, maxBytes);
#endif
    }
    static std::optional<std::uint64_t> hash_stream_content(std::istream &in, std::uintmax_t maxBytes)
    {
      std::uint64_t h = FNV_OFFSET;
      char buffer[64 * 1024];
      std::uintmax_t total = 0;
      while (in)
      {
        const auto count = std::min<std::uintmax_t>(sizeof(buffer), maxBytes - total);
        if (count == 0)
        {
          if (in.peek() != std::char_traits<char>::eof()) return std::nullopt;
          break;
        }
        in.read(buffer, static_cast<std::streamsize>(count));
        const std::streamsize n = in.gcount();

        if (n > 0)
        {
          VIX_INPUT_ADD(fileHashBytes, static_cast<std::uint64_t>(n));
          total += static_cast<std::uintmax_t>(n);
          h = fnv_mix(
              h,
              buffer,
              static_cast<std::size_t>(n));
        }
      }

      if (in.bad())
        return std::nullopt;
      return h;
    }

    struct InputFileFingerprint
    {
      bool present{false};
      std::uint64_t contentHash{0};
      std::uint64_t size{0};
    };

    template <typename ReadFingerprint>
    static std::optional<std::string> compute_input_hash_with(
        const fs::path &source,
        const std::vector<fs::path> &dependencies,
        ReadFingerprint &&readFingerprint)
    {
      VIX_INPUT_COUNT(inputHashRequests);
      VIX_INPUT_TIMER(inputHashNs);
      std::uint64_t h = FNV_OFFSET;

      const auto mix_file = [&](const fs::path &path,
                                const std::string &normalized)
      {
        h = fnv_mix_string(h, normalized);
        const auto fingerprint = readFingerprint(path);
        if (!fingerprint)
          return false;
        if (!fingerprint->present)
        {
          h = fnv_mix_string(h, "<missing>");
          return true;
        }
        h = fnv_mix_string(h, "<present>");
        h = fnv_mix(h, &fingerprint->contentHash,
                    sizeof(fingerprint->contentHash));
        h = fnv_mix_string(h, std::to_string(fingerprint->size));
        return true;
      };

      if (!mix_file(source, normalize_path_string(source)))
        return std::nullopt;

      struct NormalizedDependency
      {
        fs::path path;
        std::string normalized;
      };
      std::vector<NormalizedDependency> sortedDeps;
      sortedDeps.reserve(dependencies.size());
      for (const auto &dependency : dependencies)
        sortedDeps.push_back({dependency, normalize_path_string(dependency)});
      std::sort(sortedDeps.begin(), sortedDeps.end(),
                [](const NormalizedDependency &a, const NormalizedDependency &b)
                { return a.normalized < b.normalized; });
      sortedDeps.erase(std::unique(sortedDeps.begin(), sortedDeps.end(),
                                   [](const NormalizedDependency &a,
                                      const NormalizedDependency &b)
                                   { return a.normalized == b.normalized; }),
                       sortedDeps.end());
      for (const auto &dependency : sortedDeps)
        if (!mix_file(dependency.path, dependency.normalized))
          return std::nullopt;
      return hex64(h);
    }

#if defined(__linux__) || defined(__APPLE__)
    struct NativeFileObservation
    {
      bool present{false};
      struct stat link{};
      struct stat target{};
    };

    static std::optional<NativeFileObservation> observe_input_file(
        const fs::path &path, bool content = false)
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

    static bool same_stat_observation(const struct stat &a,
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

    static bool same_input_observation(const NativeFileObservation &a,
                                       const NativeFileObservation &b)
    {
      return a.present && b.present &&
             same_stat_observation(a.link, b.link) &&
             same_stat_observation(a.target, b.target);
    }
#elif defined(_WIN32)
    using NativeFileObservation = detail::WindowsInputObservation;
    static std::optional<NativeFileObservation> observe_input_file(const fs::path &path, bool content = false)
    { return detail::observe_windows_input(path, content); }
    static bool same_input_observation(const NativeFileObservation &left, const NativeFileObservation &right)
    { return detail::same_windows_input(left, right); }
#endif

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    static bool reusable_input_observation(const NativeFileObservation &previous, const NativeFileObservation &current)
    {
#ifdef _WIN32
      // Acquisition of the current read lease refuses an active writer. Only
      // a journal-backed observation can reuse bytes after the preceding
      // lease ended; size/time/file-ID alone cannot certify that interval.
      if (!previous.target.usn || !*previous.target.usn || !current.target.usn || !*current.target.usn) return false;
#endif
      return same_input_observation(previous, current);
    }
    static NativeFileObservation retain_input_observation(NativeFileObservation observation)
    {
#ifdef _WIN32
      // Keep metadata, not a long-lived write exclusion on the user's files.
      // Each future lookup must acquire and validate its own read lease.
      observation.lease.reset();
#endif
      return observation;
    }
    static std::optional<std::uintmax_t> observed_file_size(const NativeFileObservation &observation)
    {
#ifdef _WIN32
      return observation.target.size;
#else
      if (observation.target.st_size < 0) return std::nullopt;
      return static_cast<std::uintmax_t>(observation.target.st_size);
#endif
    }
    static std::optional<std::uint64_t> hash_observed_file(const fs::path &path, const NativeFileObservation &observation, std::uintmax_t maxBytes)
    {
#ifdef _WIN32
      VIX_INPUT_COUNT(fileHashRequests); VIX_INPUT_FILE(path); VIX_INPUT_TIMER(fileHashNs);
      (void)path;
      try { detail::WindowsInputStream input{observation.lease}; return hash_stream_content(input.stream, maxBytes); }
      catch (const std::ios_base::failure &) { return std::nullopt; }
#else
      (void)observation;
      return hash_file_content(path, maxBytes);
#endif
    }
    static std::optional<std::string> sha256_observed_file(const fs::path &path, const NativeFileObservation &observation, std::uintmax_t maxBytes)
    {
#ifdef _WIN32
      (void)path;
      try { detail::WindowsInputStream input{observation.lease}; return detail::sha256_stream_bounded(input.stream, maxBytes); }
      catch (const std::ios_base::failure &) { return std::nullopt; }
#else
      (void)observation;
      return sha256_file_bounded(path, maxBytes);
#endif
    }
#endif
  } // namespace

  struct InputFingerprintSession::Impl
  {
    bool failed{false};
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    static constexpr std::size_t maxRetainedPaths = 8192;
    struct RetainedFingerprint
    {
      NativeFileObservation observation;
      InputFileFingerprint fingerprint;
    };
    std::map<std::string, RetainedFingerprint> retained;
    struct RetainedSha256
    {
      NativeFileObservation observation;
      std::string digest;
    };
    std::map<std::string, RetainedSha256> retainedSha256;
#endif

    std::optional<std::string> sha256(const fs::path &path,
        std::uintmax_t maxBytes = std::numeric_limits<std::uintmax_t>::max())
    {
      if (failed) return std::nullopt;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      std::error_code error;
      const auto absolute = fs::absolute(path, error);
      if (error) { failed = true; return std::nullopt; }
      const auto rawKey = absolute.generic_u8string(); const std::string key{rawKey.begin(), rawKey.end()};
      const auto before = observe_input_file(absolute, true);
      if (!before) { failed = true; return std::nullopt; }
      if (!before->present) { retainedSha256.erase(key); return std::nullopt; }
      const auto size = observed_file_size(*before);
      if (!size || *size > maxBytes)
        return std::nullopt;
      const auto previous = retainedSha256.find(key);
      if (previous != retainedSha256.end() && reusable_input_observation(previous->second.observation, *before))
        return previous->second.digest;
      const auto digest = sha256_observed_file(absolute, *before, maxBytes);
      const auto after = observe_input_file(absolute, true);
      if (!digest || !after || !same_input_observation(*before, *after))
      { failed = true; return std::nullopt; }
      if (previous != retainedSha256.end() || retained.size() + retainedSha256.size() < maxRetainedPaths)
        retainedSha256.insert_or_assign(key, RetainedSha256{retain_input_observation(*after), *digest});
      return digest;
#else
      // A size/time observation cannot authorize reuse. Other platforms read
      // all bytes on every request until a stronger file observation exists.
      std::error_code error;
      const auto size = fs::file_size(path, error);
      if (error || size > maxBytes) return std::nullopt;
      const auto modified = fs::last_write_time(path, error);
      if (error) return std::nullopt;
      const auto digest = sha256_file_bounded(path, maxBytes);
      const auto currentSize = fs::file_size(path, error);
      if (!digest || error || size != currentSize) { failed = true; return std::nullopt; }
      const auto currentModified = fs::last_write_time(path, error);
      if (error || modified != currentModified) { failed = true; return std::nullopt; }
      return digest;
#endif
    }

    std::optional<InputFileFingerprint> read(const fs::path &path,
        std::uintmax_t maxBytes = std::numeric_limits<std::uintmax_t>::max())
    {
      if (failed)
        return std::nullopt;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      std::error_code ec;
      const auto absolute = fs::absolute(path, ec);
      if (ec)
      {
        failed = true;
        return std::nullopt;
      }
      const auto rawKey = absolute.generic_u8string(); const std::string key{rawKey.begin(), rawKey.end()};
      const auto before = observe_input_file(absolute, true);
      if (!before)
      {
        failed = true;
        return std::nullopt;
      }
      if (!before->present)
      {
        retained.erase(key);
        return InputFileFingerprint{};
      }
      const auto size = observed_file_size(*before);
      if (!size || *size > maxBytes)
        return std::nullopt;
      const auto retainedFile = retained.find(key);
      if (retainedFile != retained.end() &&
          reusable_input_observation(retainedFile->second.observation, *before))
      {
        VIX_INPUT_COUNT(fingerprintReuses);
        return retainedFile->second.fingerprint;
      }
      const auto contentHash = hash_observed_file(absolute, *before, maxBytes);
      const auto after = observe_input_file(absolute, true);
      if (!contentHash || !after ||
          !same_input_observation(*before, *after))
      {
        failed = true;
        return std::nullopt;
      }
      const InputFileFingerprint fingerprint{
          true, *contentHash,
          static_cast<std::uint64_t>(*size)};
      if (retainedFile != retained.end() || retained.size() + retainedSha256.size() < maxRetainedPaths)
        retained.insert_or_assign(key, RetainedFingerprint{retain_input_observation(*after), fingerprint});
      return fingerprint;
#else
      if (!file_exists(path))
        return InputFileFingerprint{};
      if (file_size_or_zero(path) > maxBytes) return std::nullopt;
      const auto contentHash = hash_file_content(path, maxBytes);
      if (!contentHash)
      {
        failed = true;
        return std::nullopt;
      }
      return InputFileFingerprint{true, *contentHash, file_size_or_zero(path)};
#endif
    }
  };

  InputFingerprintSession::InputFingerprintSession()
      : impl_(std::make_unique<Impl>()) {}

  InputFingerprintSession::~InputFingerprintSession() = default;
  InputFingerprintSession::InputFingerprintSession(InputFingerprintSession &&) noexcept = default;
  InputFingerprintSession &InputFingerprintSession::operator=(InputFingerprintSession &&) noexcept = default;

  std::optional<std::string> InputFingerprintSession::compute_input_hash(
      const fs::path &source,
      const std::vector<fs::path> &dependencies)
  {
    if (!impl_ || impl_->failed)
      return std::nullopt;
    return compute_input_hash_with(source, dependencies,
        [this](const fs::path &path) { return impl_->read(path); });
  }

  std::optional<std::string> InputFingerprintSession::sha256_file_identity(const fs::path &path)
  { return impl_ ? impl_->sha256(path) : std::nullopt; }

  std::optional<std::string> InputFingerprintSession::sha256_file_identity_bounded(const fs::path &path, std::uintmax_t maxBytes)
  { return impl_ ? impl_->sha256(path, maxBytes) : std::nullopt; }

  std::optional<std::string> InputFingerprintSession::file_content_identity(
      const fs::path &path)
  { return file_content_identity_bounded(path, std::numeric_limits<std::uintmax_t>::max()); }

  std::optional<std::string> InputFingerprintSession::file_content_identity_bounded(
      const fs::path &path, std::uintmax_t maxBytes)
  {
    if (!impl_ || impl_->failed)
      return std::nullopt;
    const auto fingerprint = impl_->read(path, maxBytes);
    if (!fingerprint || !fingerprint->present)
      return std::nullopt;
    return std::to_string(fingerprint->size) + ":" +
           hex64(fingerprint->contentHash);
  }

  std::optional<std::string> InputFingerprintSession::file_observation_identity(const fs::path &path, bool followTarget) const
  {
    if (!impl_ || impl_->failed) return std::nullopt;
#if defined(__linux__) || defined(__APPLE__)
    const auto observed = observe_input_file(path);
    if (!observed) return std::nullopt;
    std::ostringstream record;
    record.imbue(std::locale::classic());
    record << (followTarget ? "native-file-observation-v1:" : "native-file-binding-v1:") << observed->present;
    const struct stat empty{};
    for (const auto *value : {&observed->link, followTarget ? &observed->target : &empty})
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
    const auto observed = observe_input_file(path);
    if (!observed) return std::nullopt;
    return std::string{followTarget ? "native-file-observation-v1:windows:" : "native-file-binding-v1:windows:"} +
        detail::windows_input_facts_identity(observed->link) + ':' +
        (followTarget ? detail::windows_input_facts_identity(observed->target) : std::string{});
#else
    (void)path; (void)followTarget;
    return std::nullopt;
#endif
  }

  std::optional<std::string> InputFingerprintSession::namespace_entry_identity(const fs::path &path) const
  {
    if (!impl_ || impl_->failed) return std::nullopt;
#if defined(__linux__) || defined(__APPLE__)
    const auto observed = observe_input_file(path);
    if (!observed) return std::nullopt;
    const auto &value = observed->target.st_mode ? observed->target : observed->link;
    const auto accessible = [&](int mode) -> std::optional<bool> {
      if (::faccessat(AT_FDCWD, path.c_str(), mode, AT_EACCESS) == 0) return true;
      if (errno == EACCES || errno == EPERM || errno == ENOENT || errno == ENOTDIR) return false;
      return std::nullopt;
    };
    const auto readable = accessible(R_OK);
    const auto searchable = S_ISDIR(value.st_mode) ? accessible(X_OK) : std::optional<bool>{true};
    if (!readable || !searchable) return std::nullopt;
    return std::string{*readable ? "lookup-entry-v1:readable:" : "lookup-entry-v1:unreadable:"} +
        (*searchable ? "searchable:" : "unsearchable:") + std::to_string(static_cast<std::uintmax_t>(value.st_mode)) + ":" +
        std::to_string(static_cast<std::uintmax_t>(value.st_uid)) + ":" + std::to_string(static_cast<std::uintmax_t>(value.st_gid));
#elif defined(_WIN32)
    return detail::windows_namespace_entry_identity(path);
#else
    (void)path;
    return std::nullopt;
#endif
  }

  std::optional<std::string> InputFingerprintSession::namespace_access_identity() const
  {
    if (!impl_ || impl_->failed) return std::nullopt;
#if defined(__linux__) || defined(__APPLE__)
    const auto count = ::getgroups(0, nullptr);
    if (count < 0 || count > 65536) return std::nullopt;
    std::vector<gid_t> groups(static_cast<std::size_t>(count));
    const auto actual = ::getgroups(count, groups.data());
    if (actual < 0 || actual > count) return std::nullopt;
    groups.resize(static_cast<std::size_t>(actual));
    std::sort(groups.begin(), groups.end());
    std::string identity = "lookup-access-v1:" + std::to_string(static_cast<std::uintmax_t>(::geteuid())) + ":" +
        std::to_string(static_cast<std::uintmax_t>(::getegid()));
    for (const auto group : groups) identity += ":" + std::to_string(static_cast<std::uintmax_t>(group));
    return identity;
#elif defined(_WIN32)
    return detail::windows_namespace_access_identity();
#else
    return std::nullopt;
#endif
  }

  bool InputFingerprintSession::valid() const noexcept
  {
    return impl_ && !impl_->failed;
  }

  bool ObjectCacheEntry::valid() const
  {
    return !key.empty() && !object.empty();
  }

  ObjectCache::ObjectCache(fs::path buildDir)
  {
    (void)buildDir;

    /*
     * The object cache must survive build directory deletion.
     *
     * Old layout:
     *   <build-dir>/.vix/objects
     *
     * New layout:
     *   ~/.vix/cache/objects
     *
     * This makes warm object cache builds possible even after:
     *   rm -rf build-ninja
     */
    root_ = global_object_cache_root();
  }

  ObjectCache::ObjectCache(fs::path buildDir, fs::path cacheRoot)
  {
    (void)buildDir;
    root_ = std::move(cacheRoot);
  }

  const fs::path &ObjectCache::root() const
  {
    return root_;
  }

  fs::path ObjectCache::index_path() const
  {
    return root_ / "index.vix";
  }

  fs::path ObjectCache::object_path_for_key(const std::string &key) const
  {
    return root_ / key / "object.o";
  }

  fs::path ObjectCache::dependency_path_for_key(const std::string &key) const
  {
    return root_ / key / "object.d";
  }

  bool ObjectCache::ensure_layout() const
  {
    return ensure_dir(root_);
  }

  std::string ObjectCache::compute_input_hash(
      const fs::path &source,
      const std::vector<fs::path> &dependencies)
  {
    return compute_input_hash_with(source, dependencies,
        [](const fs::path &path) -> std::optional<InputFileFingerprint>
        {
          if (!file_exists(path))
            return InputFileFingerprint{};
          const auto hash = hash_file_content(path);
          if (!hash) return std::nullopt;
          return InputFileFingerprint{
              true, *hash,
              file_size_or_zero(path)};
        }).value_or("");
  }

  std::string ObjectCache::compute_object_key(
      const fs::path &source,
      const std::string &inputHash,
      const std::string &commandHash,
      const std::string &buildFingerprint)
  {
    if (inputHash.empty()) return {};
    std::uint64_t h = FNV_OFFSET;

    h = fnv_mix_string(h, normalize_path_string(source));
    h = fnv_mix_string(h, inputHash);
    h = fnv_mix_string(h, commandHash);
    h = fnv_mix_string(h, buildFingerprint);

    return hex64(h);
  }

  std::optional<std::string> ObjectCache::file_content_identity(const fs::path &path)
  {
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    const auto before = observe_input_file(path, true);
    if (!before || !before->present)
      return std::nullopt;
#else
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec)
      return std::nullopt;
    const auto size = fs::file_size(path, ec);
    if (ec)
      return std::nullopt;
    const auto modified = fs::last_write_time(path, ec);
    if (ec)
      return std::nullopt;
#endif
    const auto hash =
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
        hash_observed_file(path, *before, std::numeric_limits<std::uintmax_t>::max());
#else
        hash_file_content(path);
#endif
    if (!hash)
      return std::nullopt;
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    const auto after = observe_input_file(path, true);
    if (!after || !same_input_observation(*before, *after))
      return std::nullopt;
#else
    if (fs::file_size(path, ec) != size || ec ||
        fs::last_write_time(path, ec) != modified || ec)
      return std::nullopt;
#endif
    return hex64(*hash);
  }

  bool ObjectCache::exists(const std::string &key) const
  {
    if (key.empty())
      return false;

    return read_entry(key).has_value();
  }

  std::optional<ObjectCacheEntry> ObjectCache::read_entry(
      const std::string &key) const
  {
    const detail::ArtifactDirectoryLock lock(root_ / key);
    if (key.empty() || !lock.valid()) return std::nullopt;
    return read_entry_unlocked(key);
  }

  std::optional<ObjectCacheEntry> ObjectCache::read_entry_unlocked(
      const std::string &key) const
  {
    if (key.empty())
      return std::nullopt;

    const fs::path manifest = root_ / key / "manifest.json";

    if (!file_exists(manifest))
      return std::nullopt;

    const std::string content = read_text_file_or_empty(manifest);

    if (content.empty())
      return std::nullopt;

    ObjectCacheEntry entry;
    entry.key = extract_json_string(content, "key");
    const auto sourceText = extract_json_string(content, "source"), objectText = extract_json_string(content, "object"),
        dependencyText = extract_json_string(content, "dependency_file");
    if (sourceText.find('\0') != sourceText.npos || objectText.find('\0') != objectText.npos || dependencyText.find('\0') != dependencyText.npos)
      return std::nullopt;
    try
    {
      entry.source = fs::path{std::u8string{sourceText.begin(), sourceText.end()}};
      entry.object = fs::path{std::u8string{objectText.begin(), objectText.end()}};
      entry.dependencyFile = fs::path{std::u8string{dependencyText.begin(), dependencyText.end()}};
    }
    catch (const fs::filesystem_error &) { return std::nullopt; }
    entry.commandHash = extract_json_string(content, "command_hash");
    entry.inputHash = extract_json_string(content, "input_hash");
    entry.finalHash = extract_json_string(content, "final_hash");
    entry.objectSize = extract_json_u64(content, "object_size");
    entry.updatedUnixMs = extract_json_u64(content, "updated_unix_ms");
    entry.objectContentHash = extract_json_string(content, "object_content_hash");
    entry.dependencyContentHash = extract_json_string(content, "dependency_content_hash");
    const auto validDigest = [](const std::string &value)
    {
      return value.size() == 16 && std::all_of(value.begin(), value.end(), [](char c)
      { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    };
    // Legacy entries lack evidence of the bytes actually produced. They are
    // safe misses and are replaced only by a new successful compilation.
    if (!validDigest(entry.objectContentHash) ||
        (entry.dependencyFile.empty() ? !entry.dependencyContentHash.empty()
                                     : !validDigest(entry.dependencyContentHash)))
      return std::nullopt;

    if (!entry.valid() || entry.key != key || entry.finalHash != key ||
        entry.object != object_path_for_key(key).lexically_normal() ||
        (!entry.dependencyFile.empty() &&
         entry.dependencyFile != dependency_path_for_key(key).lexically_normal()))
      return std::nullopt;

    if (!file_exists(entry.object) ||
        file_size_or_zero(entry.object) != entry.objectSize)
      return std::nullopt;
    if (!entry.dependencyFile.empty() && !file_exists(entry.dependencyFile))
      return std::nullopt;

    return entry;
  }

  bool ObjectCache::store(
      const std::string &key,
      const fs::path &source,
      const fs::path &objectPath,
      const fs::path &dependencyFilePath,
      const std::string &inputHash,
      const std::string &commandHash) const
  {
    if (key.empty())
      return false;

    if (!file_exists(objectPath))
      return false;

    if (!ensure_layout())
      return false;

    const fs::path entryDir = root_ / key;

    if (!ensure_dir(entryDir))
      return false;

    const detail::ArtifactDirectoryLock lock(entryDir);
    if (!lock.valid()) return false;
    const fs::path cachedObject = object_path_for_key(key);
    const fs::path cachedDep = dependency_path_for_key(key);

    std::string objectContentHash, dependencyContentHash;
    if (!copy_file_replace(objectPath, cachedObject, {}, &objectContentHash))
      return false;

    const bool hasDependencyFile = file_exists(dependencyFilePath);
    if (hasDependencyFile && !copy_file_replace(dependencyFilePath, cachedDep, {}, &dependencyContentHash))
      return false;

    ObjectCacheEntry entry;
    entry.key = key;
    entry.source = normalize_dependency_path(source);
    entry.object = cachedObject.lexically_normal();
    entry.dependencyFile = hasDependencyFile ? cachedDep.lexically_normal() : fs::path{};
    entry.commandHash = commandHash;
    entry.inputHash = inputHash;
    entry.finalHash = key;
    entry.objectSize = file_size_or_zero(cachedObject);
    entry.updatedUnixMs = now_unix_ms();
    entry.objectContentHash = std::move(objectContentHash);
    entry.dependencyContentHash = std::move(dependencyContentHash);

    std::ostringstream manifest;
    manifest << "{\n";
    manifest << "  \"key\": \"" << json_escape(entry.key) << "\",\n";
    manifest << "  \"source\": \"" << json_escape(cache_path_text(entry.source)) << "\",\n";
    manifest << "  \"object\": \"" << json_escape(cache_path_text(entry.object)) << "\",\n";
    manifest << "  \"dependency_file\": \"" << json_escape(cache_path_text(entry.dependencyFile)) << "\",\n";
    manifest << "  \"command_hash\": \"" << json_escape(entry.commandHash) << "\",\n";
    manifest << "  \"input_hash\": \"" << json_escape(entry.inputHash) << "\",\n";
    manifest << "  \"final_hash\": \"" << json_escape(entry.finalHash) << "\",\n";
    manifest << "  \"object_size\": \"" << entry.objectSize << "\",\n";
    manifest << "  \"object_content_hash\": \"" << entry.objectContentHash << "\",\n";
    manifest << "  \"dependency_content_hash\": \"" << entry.dependencyContentHash << "\",\n";
    manifest << "  \"updated_unix_ms\": \"" << entry.updatedUnixMs << "\"\n";
    manifest << "}\n";

    if (!write_text_file_atomic(entryDir / "manifest.json", manifest.str()))
      return false;

    std::ofstream index(index_path(), std::ios::app);
    if (index)
    {
      index << key << "\t"
            << normalize_path_string(entry.source) << "\t"
            << normalize_path_string(entry.object) << "\t"
            << normalize_path_string(entry.dependencyFile) << "\t"
            << entry.inputHash << "\t"
            << entry.commandHash << "\t"
            << entry.updatedUnixMs << "\n";
    }

    return true;
  }

  ObjectCacheResult ObjectCache::restore(
      const std::string &key,
      const fs::path &destinationObject,
      const fs::path &destinationDependencyFile) const
  {
    ObjectCacheResult result;

    const detail::ArtifactDirectoryLock lock(root_ / key);
    if (key.empty() || !lock.valid()) return result;
    const auto entry = read_entry_unlocked(key);
    if (!entry)
      return result;

    std::uint64_t observedHash = 0;
    const bool identical = same_file_contents(entry->object, destinationObject,
                                              &observedHash);
    if (!identical)
    {
      if (!copy_file_replace(entry->object, destinationObject,
                             entry->objectContentHash, &result.objectContentHash))
        return result;
    }
    else
    {
      result.objectContentHash = hex64(observedHash);
      if (result.objectContentHash != entry->objectContentHash) return {};
    }

    if (!entry->dependencyFile.empty())
    {
      std::uint64_t dependencyHash = 0;
      if (same_file_contents(entry->dependencyFile, destinationDependencyFile, &dependencyHash))
      {
        if (hex64(dependencyHash) != entry->dependencyContentHash) return {};
      }
      else if (!copy_file_replace(entry->dependencyFile, destinationDependencyFile,
                                  entry->dependencyContentHash))
        return {};
    }

    result.hit = true;
    result.entry = *entry;
    result.materializedObject = normalize_dependency_path(destinationObject);
    result.materializedDependencyFile = normalize_dependency_path(destinationDependencyFile);

    return result;
  }

  ObjectCacheResult ObjectCache::resolve_compile_task(
      const BuildTask &task,
      const fs::path &source,
      const std::vector<fs::path> &dependencies,
      const fs::path &objectPath,
      const fs::path &dependencyFilePath,
      const std::string &buildFingerprint) const
  {
    ObjectCacheResult result;

    if (task.kind != BuildTaskKind::Compile)
      return result;

    const auto configurationHash = build_task_configuration_hash(task);
    if (configurationHash.empty())
      return result;

    const std::string inputHash =
        compute_input_hash(source, dependencies);

    const std::string key =
        compute_object_key(
            source,
            inputHash,
            configurationHash,
            buildFingerprint);

    return restore(key, objectPath, dependencyFilePath);
  }

  ObjectCacheResult ObjectCache::resolve_compile_task(
      const BuildTask &task,
      const fs::path &source,
      const std::vector<fs::path> &dependencies,
      const fs::path &objectPath,
      const fs::path &dependencyFilePath,
      const std::string &buildFingerprint,
      InputFingerprintSession &session) const
  {
    const auto configurationHash = build_task_configuration_hash(task);
    if (task.kind != BuildTaskKind::Compile || configurationHash.empty())
      return {};
    const auto inputHash = session.compute_input_hash(source, dependencies);
    if (!inputHash)
      return {};
    const std::string key = compute_object_key(
        source, *inputHash, configurationHash, buildFingerprint);
    return restore(key, objectPath, dependencyFilePath);
  }

} // namespace vix::engine
