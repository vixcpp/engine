#include "IncludeNamespace.hpp"
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <system_error>
namespace vix::engine::native::detail
{
  namespace fs = std::filesystem;
  namespace
  {
    std::string text(const fs::path &path)
    {
      const auto bytes = path.generic_u8string();
      return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    }
    void append(std::string &output, std::string_view value)
    { output += std::to_string(value.size()); output.push_back(':'); output += value; }
    bool missing(const std::error_code &error)
    { return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory; }
  }

  bool IncludeNamespaceSession::charge(std::size_t bytes)
  {
    if (!issue_.empty()) return false;
    if (bytes > limits_.bytes - bytes_)
    { issue_ = "native include namespace exceeds its observation byte budget"; return false; }
    bytes_ += bytes; return true;
  }

  std::optional<fs::path> IncludeNamespaceSession::canonical(const fs::path &path)
  {
    std::error_code error;
    const auto resolved = fs::weakly_canonical(path, error);
    if (error || resolved.empty())
    { issue_ = "cannot resolve native include namespace: " + text(path); return std::nullopt; }
    return resolved;
  }

  IncludeNamespaceSession::IncludeNamespaceSession(const NativeIncludeNamespacePolicy &policy,
      InputFingerprintSession &inputs, IncludeNamespaceLimits limits) : inputs_(inputs), limits_(limits)
  {
    const auto access = inputs_.namespace_access_identity();
    if (!access) { issue_ = "native include namespace requires a reliable access observation backend"; return; }
    accessIdentity_ = *access;
    const auto resolve = [&](const auto &from, auto &to) {
      for (const auto &path : from)
      {
        if (!charge(text(path).size() + sizeof(fs::path) + 64)) return;
        const auto resolved = canonical(path);
        if (!resolved) return;
        to.insert(*resolved);
      }
    };
    resolve(policy.excludedDirectories, excluded_);
    resolve(policy.sourceRoots, sources_);
    resolve(policy.generatedDirectories, generated_);
  }

  bool IncludeNamespaceSession::allowed(const fs::path &path) const
  {
    std::optional<fs::path> exclusion;
    for (auto parent = path; !parent.empty();)
    {
      if (excluded_.contains(parent)) { exclusion = parent; break; }
      const auto next = parent.parent_path(); if (next == parent) break; parent = next;
    }
    if (!exclusion) return true;
    for (auto parent = path; parent != *exclusion && !parent.empty();)
    {
      if (sources_.contains(parent) || generated_.contains(parent)) return true;
      const auto next = parent.parent_path(); if (next == parent) break; parent = next;
    }
    return false;
  }

  bool IncludeNamespaceSession::permitted(const fs::path &path)
  { if (!issue_.empty()) return false; const auto resolved = canonical(path); return resolved && allowed(*resolved); }

  bool IncludeNamespaceSession::record_directory(const fs::path &path, bool followTarget)
  {
    const auto resolved = followTarget ? canonical(path) : std::optional<fs::path>{path};
    if (!resolved) return false;
    const auto observed = inputs_.file_observation_identity(*resolved, followTarget);
    if (!observed) { issue_ = "cannot capture native include search-path observation"; return false; }
    const auto previous = directoryObservations_.find(*resolved);
    if (previous != directoryObservations_.end())
    {
      if (previous->second != *observed) { issue_ = "native include search path changed during observation"; return false; }
      return true;
    }
    if (!charge(text(*resolved).size() + observed->size() + 128)) return false;
    directoryObservations_.emplace(*resolved, *observed); return true;
  }

  bool IncludeNamespaceSession::observe_binding(const fs::path &path)
  {
    std::vector<fs::path> pending{path};
    std::set<fs::path> aliases;
    while (!pending.empty())
    {
      auto locator = std::move(pending.back()); pending.pop_back();
      fs::path prefix;
      for (const auto &component : locator)
      {
        if (++visits_ > limits_.visits) { issue_ = "native include namespace exceeds its traversal budget"; return false; }
        prefix /= component;
        std::error_code error;
        const auto status = fs::symlink_status(prefix, error);
        if (missing(error) || (!error && !fs::exists(status)))
        { if (!prefix.parent_path().empty() && !record_directory(prefix.parent_path())) return false; break; }
        if (error) { issue_ = "cannot observe native include search-path binding"; return false; }
        if (!fs::is_symlink(status) || !aliases.insert(prefix).second) continue;
        if (aliases.size() > 256) { issue_ = "native include search path exceeds its alias observation budget"; return false; }
        // A link binding is distinct from its target's file contents. Unused
        // symlinked log files must not become compiler byte dependencies.
        if (!record_directory(prefix, false) || !record_directory(prefix.parent_path())) return false;
        const auto target = fs::read_symlink(prefix, error);
        if (error) { issue_ = "cannot read native include search-path binding"; return false; }
        pending.push_back(target.is_absolute() ? target : prefix.parent_path() / target);
      }
    }
    return true;
  }

  bool IncludeNamespaceSession::load(const fs::path &directory)
  {
    if (nodes_.contains(directory)) return true;
    if (!issue_.empty()) return false;
    if (nodes_.size() >= limits_.directories)
    { issue_ = "native include namespace exceeds its directory budget"; return false; }
    const auto before = inputs_.file_observation_identity(directory);
    if (!before) { issue_ = "native include namespace has no reliable identity observation: " + text(directory); return false; }
    std::error_code error;
    const auto status = fs::status(directory, error);
    if (error && !missing(error)) { issue_ = "cannot inspect native include namespace: " + text(directory); return false; }
    Node node;
    if (missing(error) || !fs::is_directory(status))
    {
      node.identity = missing(error) || !fs::exists(status) ? "missing" : "not-directory";
      error.clear();
      // A newly created and removed search directory must still invalidate an
      // in-flight observation, even when its own pathname is absent again.
      for (auto parent = directory.parent_path(); !parent.empty();)
      {
        if (fs::is_directory(parent, error))
        {
          const auto observed = inputs_.file_observation_identity(parent);
          if (!observed) { issue_ = "cannot observe the parent of a missing include namespace"; return false; }
          if (!directoryObservations_.contains(parent))
          {
            if (!charge(text(parent).size() + observed->size() + 128)) return false;
            directoryObservations_.emplace(parent, *observed);
          }
          break;
        }
        if (error && !missing(error)) { issue_ = "cannot inspect the parent of a missing include namespace"; return false; }
        error.clear(); const auto next = parent.parent_path(); if (next == parent) break; parent = next;
      }
    }
    else
    {
      std::vector<std::string> records;
      bool generated = false;
      for (auto parent = directory; !parent.empty();)
      {
        if (generated_.contains(parent)) { generated = true; break; }
        const auto next = parent.parent_path(); if (next == parent) break; parent = next;
      }
      std::size_t directoryEntries = 0, directoryBytes = 0;
      fs::directory_iterator entry(directory, error), end;
      if (error) { issue_ = "cannot read native include namespace: " + text(directory); return false; }
      for (; entry != end; entry.increment(error))
      {
        if (error) { issue_ = "native include namespace enumeration failed"; return false; }
        if (generated && ++directoryEntries > 4096)
        { issue_ = "generated source include namespace exceeds its 4096-entry directory budget"; return false; }
        if (++entries_ > limits_.entries) { issue_ = "native include namespace exceeds its entry budget"; return false; }
        const auto name = entry->path().filename();
        const auto declared = directory / name;
        const auto type = entry->symlink_status(error);
        if (error) { issue_ = "cannot identify native include namespace entry"; return false; }
        auto actual = declared;
        std::string record;
        append(record, text(name));
        if (fs::is_symlink(type))
        {
          const auto target = fs::read_symlink(declared, error);
          if (error) { issue_ = "cannot observe native include namespace symlink"; return false; }
          const auto resolved = canonical(declared);
          if (!resolved) return false;
          actual = *resolved;
          record += "=symlink:"; append(record, text(target)); append(record, text(actual));
        }
        if (!allowed(actual)) continue; // Engine-owned state has explicit producer contracts.
        if (fs::is_symlink(type) && !observe_binding(declared)) return false;
        auto observedType = type;
        if (fs::is_symlink(type))
        {
          observedType = fs::status(declared, error);
          if (error && !missing(error)) { issue_ = "cannot resolve native include namespace symlink target"; return false; }
          if (missing(error)) { observedType = fs::file_status{fs::file_type::not_found}; error.clear(); }
        }
        if (fs::is_directory(observedType)) { record += "=directory"; node.directories.push_back(actual); }
        else if (fs::is_regular_file(observedType)) { record += "=file"; node.files.push_back(actual); }
        else if (!fs::exists(observedType)) record += "=missing";
        else record += "=special:" + std::to_string(static_cast<int>(observedType.type()));
        const auto lookup = inputs_.namespace_entry_identity(declared);
        if (!lookup) { issue_ = "cannot observe native include entry permissions"; return false; }
        append(record, *lookup);
        if (generated)
        {
          if (record.size() > 4 * 1024 * 1024 - directoryBytes)
          { issue_ = "generated source include namespace exceeds its 4 MiB directory budget"; return false; }
          directoryBytes += record.size();
        }
        if (!charge(record.size() + text(actual).size() + sizeof(fs::path) + sizeof(std::string) + 64)) return false;
        records.push_back(std::move(record));
      }
      if (error) { issue_ = "native include namespace enumeration failed"; return false; }
      std::sort(records.begin(), records.end());
      std::string material;
      const auto lookup = inputs_.namespace_entry_identity(directory);
      if (!lookup) { issue_ = "cannot observe native include directory permissions"; return false; }
      append(material, *lookup);
      for (const auto &record : records) append(material, record);
      node.identity = sha256_hex(material);
    }
    const auto after = inputs_.file_observation_identity(directory);
    if (!after || *after != *before) { issue_ = "native include namespace changed during observation"; return false; }
    if (!charge(text(directory).size() * 2 + before->size() + sizeof(Node) + 256)) return false;
    directoryObservations_.emplace(directory, *before);
    nodes_.emplace(directory, std::move(node));
    return true;
  }

  std::optional<std::string> IncludeNamespaceSession::identity(const fs::path &root)
  {
    if (!issue_.empty()) return std::nullopt;
    const auto resolved = canonical(root);
    if (!resolved) return std::nullopt;
    if (!allowed(*resolved))
    { issue_ = "native compiler include root points into private build state; declare generated inputs through their producer"; return std::nullopt; }
    if (const auto retained = roots_.find(root); retained != roots_.end()) return retained->second;
    if (!observe_binding(root)) return std::nullopt;
    std::set<fs::path> seen;
    std::vector<fs::path> pending{*resolved};
    while (!pending.empty())
    {
      auto path = std::move(pending.back()); pending.pop_back();
      if (++visits_ > limits_.visits) { issue_ = "native include namespace exceeds its traversal budget"; return std::nullopt; }
      if (!seen.insert(path).second) continue;
      if (!load(path)) return std::nullopt;
      for (const auto &child : nodes_.at(path).directories) pending.push_back(child);
    }
    std::string material{"native-include-namespace-v2\n"};
    append(material, accessIdentity_);
    append(material, text(*resolved));
    for (const auto &path : seen) { append(material, text(path)); append(material, nodes_.at(path).identity); }
    const auto digest = sha256_hex(material);
    if (!charge(text(root).size() + digest.size() + 128)) return std::nullopt;
    roots_.emplace(root, digest);
    return digest;
  }

  bool IncludeNamespaceSession::observe_files(const std::vector<fs::path> &roots)
  {
    if (!issue_.empty()) return false;
    std::vector<fs::path> pending;
    for (const auto &root : roots)
    {
      if (!identity(root)) return false;
      const auto resolved = canonical(root); if (!resolved) return false;
      pending.push_back(*resolved);
    }
    while (!pending.empty())
    {
      auto directory = std::move(pending.back()); pending.pop_back();
      if (++visits_ > limits_.visits) { issue_ = "native include namespace exceeds its traversal budget"; return false; }
      if (!observedFileDirectories_.insert(directory).second) continue;
      const auto &node = nodes_.at(directory);
      for (const auto &child : node.directories) pending.push_back(child);
      for (const auto &file : node.files)
      {
        if (fileObservations_.contains(file)) continue;
        const auto observed = inputs_.file_observation_identity(file);
        if (!observed) { issue_ = "cannot capture native compiler input observation"; return false; }
        if (!charge(text(file).size() + observed->size() + 128)) return false;
        fileObservations_.emplace(file, *observed);
      }
    }
    return true;
  }

  std::shared_ptr<const std::map<fs::path, std::string>> IncludeNamespaceSession::release_directory_observations()
  { return std::make_shared<const std::map<fs::path, std::string>>(std::move(directoryObservations_)); }
  std::shared_ptr<const std::map<fs::path, std::string>> IncludeNamespaceSession::release_file_observations()
  { return std::make_shared<const std::map<fs::path, std::string>>(std::move(fileObservations_)); }
}
