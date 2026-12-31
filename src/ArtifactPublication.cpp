#include <vix/engine/ArtifactPublication.hpp>
#include "FileReplacement.hpp"
#include "ArtifactDirectoryLock.hpp"
#include "ArtifactPublicationPaths.hpp"

#include <vix/engine/ContentHash.hpp>
#include <sstream>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include <linux/fs.h>
#include <sys/syscall.h>
#endif

namespace vix::engine
{
  namespace fs = std::filesystem;
  namespace
  {
    std::atomic<unsigned long long> temporaryCounter{0};
    using DirectoryLock = detail::ArtifactDirectoryLock;

    struct TemporaryFiles
    {
      std::vector<fs::path> paths;
      std::vector<fs::path> directories;
      ~TemporaryFiles()
      {
        for (const auto &path : paths)
        {
          std::error_code ignored;
          fs::remove(path, ignored);
        }
        for (const auto &path : directories)
        { std::error_code ignored; fs::remove(path, ignored); }
      }
    };

    fs::path temporary_path(const fs::path &directory)
    {
      const auto tick = std::chrono::steady_clock::now()
                            .time_since_epoch().count();
      const auto sequence = temporaryCounter.fetch_add(1);
      return directory / (".vix-output-tmp-" + std::to_string(tick) +
                          "-" + std::to_string(sequence));
    }

    fs::file_status status_without_following(const fs::path &path,
                                             std::error_code &error)
    {
      auto status = fs::symlink_status(path, error);
      if (error == std::errc::no_such_file_or_directory)
      {
        error.clear();
        return fs::file_status{fs::file_type::not_found};
      }
      return status;
    }

    bool install_without_replace(const fs::path &from, const fs::path &to,
                                 std::error_code &error)
    {
      fs::create_hard_link(from, to, error);
      if (error) return false;
      std::error_code ignored;
      fs::remove(from, ignored);
      return true;
    }

    bool write_receipt(const fs::path &path, const fs::path &source,
                       const fs::path &destination,
                       const std::set<std::string> &digests, bool exists,
                       TemporaryFiles &temporary, std::string &diagnostic)
    {
      nlohmann::json document{{"format", 1},
                              {"source", detail::artifact_publication_path_text(source)},
                              {"destination", detail::artifact_publication_path_text(destination)},
                              {"sha256", digests}};
      const fs::path pending = temporary_path(path.parent_path());
      temporary.paths.push_back(pending);
      {
        std::ofstream output(pending, std::ios::binary | std::ios::trunc);
        output << document.dump() << '\n';
        output.flush();
        if (!output)
        {
          diagnostic = "cannot write standalone output ownership receipt";
          return false;
        }
      }
      std::error_code ec;
      fs::permissions(pending, fs::perms::owner_read | fs::perms::owner_write,
                      fs::perm_options::replace, ec);
      if (ec)
      {
        diagnostic = "cannot protect standalone output ownership receipt: " +
                     ec.message();
        return false;
      }
      if (exists ? !detail::replace_file(pending, path, ec)
                 : !install_without_replace(pending, path, ec))
      {
        diagnostic = "cannot publish standalone output ownership receipt: " +
                     ec.message();
        return false;
      }
      return true;
    }

    std::optional<nlohmann::json> read_publication_json(const fs::path &path)
    {
      std::error_code error;
      if (!fs::is_regular_file(status_without_following(path, error)) || error) return std::nullopt;
      std::ifstream input(path, std::ios::binary);
      char bytes[8193]{};
      input.read(bytes, static_cast<std::streamsize>(sizeof(bytes)));
      if (input.bad() || input.gcount() > 8192 || !input.eof()) return std::nullopt;
      auto value = nlohmann::json::parse(bytes, bytes + input.gcount(), nullptr, false);
      if (value.is_discarded()) return std::nullopt;
      return value;
    }

    bool read_receipt(const fs::path &path, const fs::path &source,
                      const fs::path &destination,
                      std::set<std::string> &digests)
    {
      try
      {
        const auto loaded = read_publication_json(path);
        if (!loaded) return false;
        const auto &document = *loaded;
        if (document.at("format").get<int>() != 1 ||
            document.at("source").get<std::string>() != detail::artifact_publication_path_text(source) ||
            document.at("destination").get<std::string>() != detail::artifact_publication_path_text(destination))
          return false;
        const auto listed = document.at("sha256").get<std::set<std::string>>();
        if (listed.empty()) return false;
        for (const auto &digest : listed)
          if (digest.size() != 64 ||
              !std::all_of(digest.begin(), digest.end(), [](char ch) {
                return (ch >= '0' && ch <= '9') ||
                       (ch >= 'a' && ch <= 'f');
              }))
            return false;
        digests = listed;
        return true;
      }
      catch (const std::exception &)
      {
        return false;
      }
    }

    bool executable_permissions(const fs::path &path)
    {
      std::error_code ec;
      const auto permissions = fs::status(path, ec).permissions();
      if (ec) return false;
      const auto executable = fs::perms::owner_exec | fs::perms::group_exec |
                              fs::perms::others_exec;
      return (permissions & executable) != fs::perms::none;
    }

    bool ensure_runtime_directory(const fs::path &path, bool &created,
                                  std::string &diagnostic)
    {
      std::error_code ec;
      const auto before = status_without_following(path, ec);
      if (ec || (fs::exists(before) && !fs::is_directory(before)))
      {
        diagnostic = "standalone runtime directory is obstructed: " + path.string();
        return false;
      }
      created = !fs::exists(before);
      if (created && !fs::create_directory(path, ec))
      {
        diagnostic = "cannot create standalone runtime directory: " + path.string();
        return false;
      }
      const auto after = status_without_following(path, ec);
      if (ec || !fs::is_directory(after))
      {
        diagnostic = "standalone runtime directory changed: " + path.string();
        return false;
      }
      return true;
    }

    bool copy_runtime_bounded(const fs::path &source, const fs::path &pending, std::uintmax_t limit)
    {
      std::ifstream input(source, std::ios::binary);
      std::ofstream output(pending, std::ios::binary);
      if (!input || !output) return false;
      char bytes[64 * 1024];
      while (true)
      {
        const auto wanted = static_cast<std::streamsize>(std::min<std::uintmax_t>(limit, sizeof(bytes) - 1) + 1);
        input.read(bytes, wanted);
        const auto count = input.gcount();
        if (count < 0 || static_cast<std::uintmax_t>(count) > limit || input.bad()) return false;
        output.write(bytes, count);
        if (!output) return false;
        limit -= static_cast<std::uintmax_t>(count);
        if (input.eof()) break;
        if (!input) return false;
      }
      output.flush(); return output.good();
    }

    bool publish_runtime_bundle(const fs::path &parent,
                                const SdkRuntimeBundle &bundle,
                                std::string &diagnostic,
                                std::optional<std::uintmax_t> byteLimit = std::nullopt)
    {
      const auto digestFile = [&](const fs::path &file) {
        return byteLimit ? sha256_file_bounded(file, *byteLimit) : sha256_file(file);
      };
      if (bundle.sdkFingerprint.size() != 64 ||
          !std::all_of(bundle.sdkFingerprint.begin(), bundle.sdkFingerprint.end(),
                       [](char ch) { return (ch >= '0' && ch <= '9') ||
                                            (ch >= 'a' && ch <= 'f'); }))
      {
        diagnostic = "standalone runtime SDK fingerprint is invalid";
        return false;
      }
      std::map<std::string, std::string> digests;
      for (const auto &[name, source] : bundle.libraries)
      {
        if (name.empty() || name == "." || name == ".." ||
            fs::path(name).filename() != name ||
            name.find(':') != std::string::npos ||
            name.find('\\') != std::string::npos)
        {
          diagnostic = "standalone runtime library name is invalid";
          return false;
        }
        const auto digest = digestFile(source);
        if (!digest)
        {
          diagnostic = "SDK-managed runtime library is unavailable: " + detail::artifact_publication_path_text(source);
          return false;
        }
        const auto expected = bundle.expectedDigests.find(name);
        if (expected == bundle.expectedDigests.end() || expected->second != *digest)
        {
          diagnostic = "SDK-managed runtime library no longer matches verified SDK metadata: " +
                       detail::artifact_publication_path_text(source);
          return false;
        }
        digests.emplace(name, *digest);
      }
      if (digests.empty())
      {
        if (!bundle.directoryAliases.empty())
        { diagnostic = "runtime directory aliases require a nonempty verified library closure"; return false; }
        return true;
      }
      if (bundle.directoryAliases.size() > 256 ||
          (!bundle.directoryAliases.empty() && bundle.libraries.contains(".vix-runtime")))
      { diagnostic = "runtime directory aliases exceed their budget or collide with a library"; return false; }
      for (const auto &alias : bundle.directoryAliases)
        if (alias.size() != 64 || !std::all_of(alias.begin(), alias.end(), [](char value) {
              return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); }))
        { diagnostic = "runtime directory alias must be a content fingerprint"; return false; }
      nlohmann::json expected{{"format", 1},
                                    {"sdk_fingerprint", bundle.sdkFingerprint},
                                    {"libraries", digests}};
      if (!bundle.directoryAliases.empty())
      {
        expected["format"] = 2;
        expected["directory_aliases"] = bundle.directoryAliases;
      }
      if (expected.dump().size() + 1 > 8192)
      {
        diagnostic = "runtime bundle ownership metadata exceeds 8192 bytes";
        return false;
      }
      bool createdTop = false;
      const fs::path top = detail::runtime_bundle_root(parent);
      if (!ensure_runtime_directory(top, createdTop, diagnostic)) return false;
      bool createdBundle = false;
      const fs::path directory = top / bundle.sdkFingerprint;
      if (!ensure_runtime_directory(directory, createdBundle, diagnostic)) return false;
      const fs::path receipt = directory / ".vix-runtime-receipt.json";
      std::error_code ec;
      const auto receiptStatus = status_without_following(receipt, ec);
      if (ec || (fs::exists(receiptStatus) && !fs::is_regular_file(receiptStatus)))
      {
        diagnostic = "standalone runtime receipt is obstructed";
        return false;
      }
      const bool receiptExists = fs::exists(receiptStatus);
      if (receiptExists)
      {
        try
        {
          const auto loaded = read_publication_json(receipt);
          if (!loaded || *loaded != expected)
            throw std::runtime_error("receipt mismatch");
        }
        catch (const std::exception &)
        {
          diagnostic = "standalone runtime bundle has an invalid ownership receipt";
          return false;
        }
      }
      else
      {
        if (!createdBundle)
        {
          diagnostic = "standalone runtime bundle already exists without a Vix receipt";
          return false;
        }
        TemporaryFiles temporary;
        const fs::path pending = temporary_path(directory);
        temporary.paths.push_back(pending);
        {
          std::ofstream output(pending, std::ios::binary);
          output << expected.dump() << '\n';
          output.flush();
          if (!output)
          {
            diagnostic = "cannot write standalone runtime ownership receipt";
            return false;
          }
        }
        fs::permissions(pending, fs::perms::owner_read | fs::perms::owner_write,
                        fs::perm_options::replace, ec);
        if (ec || !install_without_replace(pending, receipt, ec))
        {
          diagnostic = "cannot publish standalone runtime ownership receipt";
          return false;
        }
      }
      for (const auto &[name, source] : bundle.libraries)
      {
        const fs::path target = directory / name;
        ec.clear();
        const auto status = status_without_following(target, ec);
        if (ec || (fs::exists(status) && !fs::is_regular_file(status)))
        {
          diagnostic = "standalone runtime library destination is obstructed: " +
                       target.string();
          return false;
        }
        if (fs::exists(status))
        {
          if (digestFile(target) != std::optional<std::string>{digests.at(name)})
          {
            diagnostic = "standalone runtime library changed outside Vix: " +
                         target.string();
            return false;
          }
          continue;
        }
        TemporaryFiles temporary;
        fs::path pending = temporary_path(directory);
        if (byteLimit)
        {
          if (!fs::create_directory(pending, ec) || ec)
          { diagnostic = "cannot claim bounded runtime staging directory"; return false; }
          temporary.directories.push_back(pending);
          fs::permissions(pending, fs::perms::owner_all, fs::perm_options::replace, ec);
          if (ec) { diagnostic = "cannot protect bounded runtime staging directory"; return false; }
          pending /= "library";
        }
        temporary.paths.push_back(pending);
        const bool copied = byteLimit ? copy_runtime_bounded(source, pending, *byteLimit) :
            fs::copy_file(source, pending, fs::copy_options::none, ec);
        if (!ec && copied)
        {
          const auto permissions = fs::status(source, ec).permissions();
          if (!ec)
            fs::permissions(pending, permissions, fs::perm_options::replace, ec);
        }
        if (ec || !copied ||
            digestFile(pending) != std::optional<std::string>{digests.at(name)})
        {
          diagnostic = "cannot stage SDK-managed runtime library: " + name;
          return false;
        }
        if (!install_without_replace(pending, target, ec))
        {
          diagnostic = "cannot publish SDK-managed runtime library: " + name;
          return false;
        }
      }
      if (!bundle.directoryAliases.empty())
      {
        const auto aliases = directory / ".vix-runtime";
        bool createdAliases = false;
        if (!ensure_runtime_directory(aliases, createdAliases, diagnostic)) return false;
        for (const auto &fingerprint : bundle.directoryAliases)
        {
          const auto alias = aliases / fingerprint;
          const auto status = status_without_following(alias, ec);
          if (ec) { diagnostic = "cannot inspect runtime directory alias"; return false; }
          if (!fs::exists(status))
          {
            TemporaryFiles temporary;
            const auto pending = temporary_path(aliases);
            fs::create_directory_symlink(fs::path{".."}, pending, ec);
            if (ec) { diagnostic = "cannot stage owned runtime directory alias: " + ec.message(); return false; }
            temporary.paths.push_back(pending);
            if (!install_without_replace(pending, alias, ec))
            { diagnostic = "cannot publish owned runtime directory alias: " + ec.message(); return false; }
          }
          else if (!fs::is_symlink(status))
          { diagnostic = "runtime directory alias is obstructed"; return false; }
          if (fs::read_symlink(alias, ec) != fs::path{".."} || ec)
          { diagnostic = "runtime directory alias changed outside Vix"; return false; }
          const auto resolved = fs::canonical(alias, ec);
          if (ec || resolved != fs::canonical(directory, ec) || ec)
          { diagnostic = "runtime directory alias does not resolve to its owned closure"; return false; }
        }
      }
      (void)createdTop;
      return true;
    }

    bool publish_runtime_with_lock(const fs::path &artifactDirectory, const SdkRuntimeBundle &runtime,
        std::string &diagnostic, std::optional<std::uintmax_t> byteLimit = std::nullopt)
    {
      std::error_code ec;
      const fs::path directory = fs::canonical(artifactDirectory, ec);
      if (ec || !fs::is_directory(directory, ec) || ec)
      { diagnostic = "native artifact directory is unavailable for SDK runtime publication"; return false; }
      DirectoryLock lock(directory);
      if (!lock.valid())
      { diagnostic = "cannot lock native artifact directory for SDK runtime publication"; return false; }
      return publish_runtime_bundle(directory, runtime, diagnostic, byteLimit);
    }

    bool exchange_existing(const fs::path &pending, const fs::path &destination,
                           const std::string &expectedOld,
                           std::string &diagnostic,
                           bool &preservePending)
    {
#if defined(__linux__)
      if (::syscall(SYS_renameat2, AT_FDCWD, pending.c_str(), AT_FDCWD,
                    destination.c_str(), RENAME_EXCHANGE) != 0)
      {
        diagnostic = "cannot atomically replace standalone output: " +
                     std::error_code(errno, std::generic_category()).message();
        return false;
      }
      std::error_code ec;
      const auto displaced = status_without_following(pending, ec);
      const auto observed = ec || !fs::is_regular_file(displaced)
                                ? std::optional<std::string>{}
                                : sha256_file(pending);
      if (!observed || *observed != expectedOld)
      {
        if (::syscall(SYS_renameat2, AT_FDCWD, pending.c_str(), AT_FDCWD,
                      destination.c_str(), RENAME_EXCHANGE) != 0)
        {
          preservePending = true;
          diagnostic = "standalone output changed concurrently; prior file is retained at " +
                       pending.string();
        }
        else
          diagnostic = "standalone output changed during publication";
        return false;
      }
      return true;
#else
      std::error_code ec;
      if (!detail::replace_file(pending, destination, ec))
      {
        diagnostic = "cannot atomically replace standalone output: " + ec.message();
        return false;
      }
      (void)expectedOld;
      (void)preservePending;
      return true;
#endif
    }
  }

  StandalonePublication publish_standalone_artifact(
      const fs::path &cachedBinary, const fs::path &source,
      const fs::path &destination, const SdkRuntimeBundle *runtime)
  {
    return publish_standalone_artifact(cachedBinary, source, destination, runtime, StandaloneArtifactMode::executable);
  }

  StandalonePublication publish_standalone_artifact(
      const fs::path &cachedBinary, const fs::path &source,
      const fs::path &destination,
      const SdkRuntimeBundle *runtime, StandaloneArtifactMode mode)
  {
    StandalonePublication result;
    if (mode != StandaloneArtifactMode::executable && mode != StandaloneArtifactMode::data)
    { result.diagnostic = "unsupported standalone artifact publication mode"; return result; }
    if (runtime && mode != StandaloneArtifactMode::executable)
    { result.diagnostic = "runtime bundles require an executable artifact"; return result; }
    std::error_code ec;
    const fs::path requested = fs::absolute(destination, ec).lexically_normal();
    if (ec || requested.filename().empty())
    {
      result.diagnostic = "standalone output path is invalid";
      return result;
    }
    result.output = requested;
    const fs::path parent = fs::canonical(requested.parent_path(), ec);
    if (ec || !fs::is_directory(parent, ec) || ec)
    {
      result.diagnostic = "standalone output directory must already exist: " +
                          requested.parent_path().string();
      return result;
    }
    const fs::path final = parent / requested.filename();
    const fs::path input = fs::canonical(source, ec);
    if (ec)
    {
      result.diagnostic = "standalone source is unavailable";
      return result;
    }
    const fs::path cached = fs::canonical(cachedBinary, ec);
    if (ec || !fs::is_regular_file(cached))
    {
      result.diagnostic = "built standalone executable is unavailable";
      return result;
    }
    if (final == input || final == cached)
    {
      result.diagnostic = "standalone output collides with its source or build artifact";
      return result;
    }
    const auto digest = sha256_file(cached);
    if (!digest || (mode == StandaloneArtifactMode::executable && !executable_permissions(cached)))
    {
      result.diagnostic = mode == StandaloneArtifactMode::executable
          ? "built standalone artifact is not a readable executable"
          : "built standalone artifact is not a readable regular file";
      return result;
    }
    DirectoryLock lock(parent);
    if (!lock.valid())
    {
      result.diagnostic = "cannot lock standalone output directory";
      return result;
    }

    const auto finalStatus = status_without_following(final, ec);
    if (ec || (fs::exists(finalStatus) && !fs::is_regular_file(finalStatus)))
    {
      result.diagnostic = "standalone output is a directory, symlink or non-regular file: " +
                          requested.string();
      return result;
    }
    const bool exists = fs::exists(finalStatus);
    if (exists && (fs::equivalent(final, input, ec) ||
                   fs::equivalent(final, cached, ec)))
    {
      result.diagnostic = "standalone output collides with its source or build artifact";
      return result;
    }
    const fs::path receipt = detail::standalone_receipt_path(final);
    ec.clear();
    const auto receiptStatus = status_without_following(receipt, ec);
    if (ec || (fs::exists(receiptStatus) && !fs::is_regular_file(receiptStatus)))
    {
      result.diagnostic = "standalone output ownership receipt is obstructed";
      return result;
    }
    const bool receiptExists = fs::exists(receiptStatus);
    std::set<std::string> allowed;
    if (receiptExists && !read_receipt(receipt, input, final, allowed))
    {
      result.diagnostic = "standalone output has an invalid or unrelated ownership receipt";
      return result;
    }
    if (exists && !receiptExists)
    {
      result.diagnostic = "standalone output already exists and is not a verified Vix artifact: " +
                          requested.string();
      return result;
    }
    std::string oldDigest;
    if (exists)
    {
      const auto observed = sha256_file(final);
      if (!observed || !allowed.contains(*observed))
      {
        result.diagnostic = "standalone output changed outside Vix: " +
                            requested.string();
        return result;
      }
      oldDigest = *observed;
    }

    if (runtime && !publish_runtime_bundle(parent, *runtime, result.diagnostic))
      return result;
    if (exists && oldDigest == *digest && executable_permissions(final) == executable_permissions(cached))
    {
      result.succeeded = true;
      result.unchanged = true;
      return result;
    }

    TemporaryFiles temporary;
    const fs::path pending = temporary_path(parent);
    temporary.paths.push_back(pending);
    const bool copied = fs::copy_file(cached, pending,
                                      fs::copy_options::none, ec);
    if (ec || !copied)
    {
      result.diagnostic = "cannot prepare standalone output: " +
                          (ec ? ec.message() : "temporary path already exists");
      return result;
    }
    const auto permissions = fs::status(cached, ec).permissions();
    if (!ec)
      fs::permissions(pending, permissions, fs::perm_options::replace, ec);
    if (ec)
    {
      result.diagnostic = "cannot preserve standalone executable permissions";
      return result;
    }
    if (sha256_file(pending) != digest)
    {
      result.diagnostic = "standalone output copy failed integrity verification";
      return result;
    }
    std::set<std::string> transitional{*digest};
    if (exists) transitional.insert(oldDigest);
    if (!write_receipt(receipt, input, final, transitional, receiptExists,
                       temporary, result.diagnostic))
      return result;

    if (exists)
    {
      bool preservePending = false;
      if (!exchange_existing(pending, final, oldDigest, result.diagnostic,
                             preservePending))
      {
        if (preservePending)
          temporary.paths.erase(
              std::remove(temporary.paths.begin(), temporary.paths.end(), pending),
              temporary.paths.end());
        return result;
      }
    }
    else if (!install_without_replace(pending, final, ec))
    {
      result.diagnostic = "standalone output appeared during publication: " +
                          ec.message();
      return result;
    }
    // The transitional receipt accepts either the old or new content after
    // interruption. Narrowing it is best effort once the output is installed.
    std::string ignored;
    (void)write_receipt(receipt, input, final, {*digest}, true,
                        temporary, ignored);
    result.succeeded = true;
    return result;
  }

  bool publish_sdk_runtime_bundle(const fs::path &artifactDirectory,
                                  const SdkRuntimeBundle &runtime,
                                  std::string &diagnostic)
  { return publish_runtime_with_lock(artifactDirectory, runtime, diagnostic); }

  bool publish_runtime_bundle(const fs::path &artifactDirectory,
                              const RuntimeBundle &runtime, std::string &diagnostic)
  {
    const SdkRuntimeBundle adapted{runtime.fingerprint, runtime.libraries, runtime.expectedDigests, runtime.directoryAliases};
    return publish_runtime_with_lock(artifactDirectory, adapted, diagnostic, 64 * 1024 * 1024);
  }
}
