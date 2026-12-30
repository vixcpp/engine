#include "../src/WindowsInputFile.hpp"
#include "../src/WindowsNamespace.hpp"
#include "../src/ContentHashStream.hpp"
#include "../src/FileReplacement.hpp"
#include "../src/NativePathBindings.hpp"
#include "../src/CompilerProbeInputs.hpp"
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ContentHash.hpp>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <array>
#include <span>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
namespace d = vix::engine::detail;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix Windows inputs " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated Windows input fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view bytes)
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); output.close();
    require(output.good(), "an ended fingerprint operation retained a write exclusion on user input");
  }
  struct Junction
  {
    fs::path path;
    std::shared_ptr<d::WindowsInputHandle> handle;
    static void number(std::span<std::byte> bytes, std::size_t offset, std::uint32_t value, unsigned count)
    { for (unsigned index = 0; index < count; ++index) bytes[offset + index] = static_cast<std::byte>((value >> (index * 8)) & 255u); }
    void target(const fs::path &directory)
    {
      auto name = directory.native();
      if (name.starts_with(L"\\\\?\\")) name.erase(0, 4);
      require(!name.starts_with(L"\\\\") && directory.is_absolute() && name.size() < 4096,
          "junction fixture requires an owned local drive path");
      const auto substitute = std::wstring{L"\\??\\"} + name;
      std::vector<std::byte> bytes(16 + (substitute.size() + name.size() + 2) * 2);
      require(bytes.size() <= 16384, "fixture reparse payload exceeds its bounded record");
      number(bytes, 0, IO_REPARSE_TAG_MOUNT_POINT, 4); number(bytes, 4, static_cast<std::uint32_t>(bytes.size() - 8), 2);
      number(bytes, 10, static_cast<std::uint32_t>(substitute.size() * 2), 2);
      number(bytes, 12, static_cast<std::uint32_t>((substitute.size() + 1) * 2), 2);
      number(bytes, 14, static_cast<std::uint32_t>(name.size() * 2), 2);
      std::size_t cursor = 16;
      for (const auto part : {std::wstring_view{substitute}, std::wstring_view{name}})
      {
        for (const auto unit : part) { number(bytes, cursor, static_cast<std::uint32_t>(unit), 2); cursor += 2; }
        cursor += 2;
      }
      DWORD returned = 0;
      require(DeviceIoControl(handle->value, FSCTL_SET_REPARSE_POINT, bytes.data(), static_cast<DWORD>(bytes.size()),
          nullptr, 0, &returned, nullptr), "cannot set an owned directory junction target");
    }
    Junction(fs::path directory, const fs::path &destination) : path(std::move(directory))
    {
      fs::create_directory(path);
      handle = std::make_shared<d::WindowsInputHandle>(CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
          FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
      require(handle->value != INVALID_HANDLE_VALUE, "cannot open the owned junction fixture");
      target(destination);
    }
    ~Junction()
    {
      std::array<std::byte, 8> data{}; number(data, 0, IO_REPARSE_TAG_MOUNT_POINT, 4); DWORD returned = 0;
      if (handle) DeviceIoControl(handle->value, FSCTL_DELETE_REPARSE_POINT, data.data(), static_cast<DWORD>(data.size()), nullptr, 0, &returned, nullptr);
      handle.reset(); std::error_code error; fs::remove(path, error);
    }
    Junction(const Junction &) = delete;
    Junction &operator=(const Junction &) = delete;
  };
}
int main()
{
  try
  {
    Root root;
    const auto path = root.path / fs::path{u8"source \u00e9 data.bin"};
    const auto staging = root.path / "replacement.bin";
    const std::string a{"value=41"}, b{"value=42"};
    write(path, a);
    InputFingerprintSession session;
    const auto first = session.file_content_identity(path), firstSha = session.sha256_file_identity(path);
    require(first && firstSha == sha256_hex(a) && session.file_content_identity(path) == first &&
        session.sha256_file_identity(path) == firstSha, "Windows input hashing or unchanged reuse returned different bytes");
    const auto staticIdentity = ObjectCache::file_content_identity(path);
    require(staticIdentity && first->ends_with(*staticIdentity),
        "session and static Windows content identities disagree");
    const auto modified = fs::last_write_time(path);
    write(path, b); fs::last_write_time(path, modified);
    require(session.file_content_identity(path) != first && session.sha256_file_identity(path) == sha256_hex(b),
        "same-size Windows input mutation with restored mtime reused stale fingerprints");
    write(path, a); fs::last_write_time(path, modified);
    require(session.file_content_identity(path) == first && session.sha256_file_identity(path) == firstSha,
        "Windows input A-B-A did not return to the actual original bytes");
    {
      const auto locked = d::observe_windows_input(path, true);
      require(locked && locked->present && locked->lease, "Windows source read lease was not acquired");
      const auto writer = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      const auto writerError = GetLastError();
      if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
      require(writer == INVALID_HANDLE_VALUE && writerError == ERROR_SHARING_VIOLATION,
          "an active content read lease admitted a concurrent in-place writer");
      write(staging, b);
      std::error_code error;
      require(d::replace_file(staging, path, error), "a Windows read lease prevented supported atomic path replacement");
      d::WindowsInputStream original{locked->lease};
      require(d::sha256_stream_bounded(original.stream, a.size()) == sha256_hex(a),
          "opened-handle hashing silently switched to a replacement at the logical path");
      const auto replacement = d::observe_windows_input(path, true);
      require(replacement && replacement->target.fileId != locked->target.fileId && session.sha256_file_identity(path) == sha256_hex(b),
          "physical identity change did not invalidate the fingerprint at a replaced Windows path");
    }
    write(path, a);
    const auto writable = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(writable != INVALID_HANDLE_VALUE, "content leases survived their operation scope");
    {
      const auto owner = std::make_shared<d::WindowsInputHandle>(writable);
      require(!session.sha256_file_identity(path), "a new fingerprint operation accepted an already active writer");
      require(ObjectCache::compute_input_hash(path, {}).empty() && ObjectCache::compute_object_key(path, "", "command", "context").empty(),
          "a failed Windows input read was converted into a valid object cache key");
      d::WindowsInputStream denied{owner};
      require(!d::sha256_stream_bounded(denied.stream, 64), "ReadFile failure on a write-only handle certified an empty/prefix digest");
    }
    InputFingerprintSession recovered;
    require(recovered.sha256_file_identity(path) == sha256_hex(a), "new Windows observation did not recover after a writer closed");
    const auto absent = d::observe_windows_input(root.path / "missing", true);
    require(absent && !absent->present && !absent->link.exists, "missing Windows input acquired an invented identity");
    const auto directory = d::observe_windows_input(root.path, false);
    require(directory && !directory->present && directory->link.directory, "Windows directory was mistaken for regular input content");
    const auto principal = recovered.namespace_access_identity();
    require(principal && recovered.namespace_access_identity() == principal,
        "Windows primary security principal has no stable bounded observation");
    const auto permissions = recovered.namespace_entry_identity(path);
    require(permissions && recovered.namespace_entry_identity(path) == permissions &&
        recovered.namespace_entry_identity(root.path).has_value(), "Windows lookup permissions cannot be observed");
    write(path, b);
    require(recovered.namespace_entry_identity(path) == permissions,
        "ordinary byte changes contaminated the Windows namespace permission identity");
    require(recovered.namespace_entry_identity(root.path / "missing") == "lookup-entry-v1:windows:missing",
        "missing Windows lookup entry has no explicit identity");
    const auto attributes = GetFileAttributesW(path.c_str());
    require(attributes != INVALID_FILE_ATTRIBUTES && SetFileAttributesW(path.c_str(), attributes | FILE_ATTRIBUTE_READONLY),
        "cannot change fixture lookup attributes");
    const auto changedPermissions = recovered.namespace_entry_identity(path);
    const auto restoredAttributes = SetFileAttributesW(path.c_str(), attributes);
    require(restoredAttributes && changedPermissions && changedPermissions != permissions &&
        recovered.namespace_entry_identity(path) == permissions, "Windows lookup attributes did not invalidate and recover their identity");
    auto invalid = path.native(); invalid.push_back(L'\0'); invalid += L"suffix";
    require(!d::observe_windows_input(fs::path{invalid}, true),
        "an embedded NUL path silently observed a different Windows file");
    {
      require(ImpersonateSelf(SecurityImpersonation), "cannot enter fixture thread impersonation");
      struct Revert { ~Revert() { RevertToSelf(); } } revert;
      require(!recovered.namespace_access_identity(), "thread impersonation certified a different subprocess primary principal");
    }
    require(recovered.namespace_access_identity() == principal, "primary security observation failed to recover after impersonation");
    write(path, a);
    InputFingerprintSession mappedSession;
    require(mappedSession.sha256_file_identity(path) == sha256_hex(a), "cannot observe bytes before the mapped-write fixture");
    {
      const auto file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      require(file != INVALID_HANDLE_VALUE, "cannot open fixture file for mapping");
      d::WindowsInputHandle fileOwner{file};
      const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
      require(mapping != nullptr, "cannot create fixture writable mapping");
      d::WindowsInputHandle mappingOwner{mapping};
      const auto view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, a.size());
      require(view != nullptr, "cannot open fixture writable mapped view");
      struct View { void *value; ~View() { UnmapViewOfFile(value); } } viewOwner{view};
      CloseHandle(fileOwner.value); fileOwner.value = INVALID_HANDLE_VALUE;
      // The section/view remain alive after the original writer handle closes.
      // FlushViewOfFile does not guarantee a corresponding metadata update.
      for (const auto &bytes : {b, a})
      {
        std::memcpy(view, bytes.data(), bytes.size());
        require(FlushViewOfFile(view, bytes.size()), "cannot flush fixture mapped bytes");
        const auto observed = mappedSession.sha256_file_identity(path);
        require(!observed || *observed == sha256_hex(bytes),
            "a mapped same-size A-B-A write reused stale Windows content from metadata");
      }
    }
    InputFingerprintSession afterMapping;
    require(afterMapping.sha256_file_identity(path) == sha256_hex(a), "Windows input did not recover after mapped views closed");
    require(!recovered.sha256_file_identity_bounded(path, a.size() - 1), "Windows leased hashing ignored its input size limit");
    {
      namespace nd = vix::engine::native::detail;
      const auto firstSdk = root.path / fs::path{u8"SDK A \u00e9"}, secondSdk = root.path / fs::path{u8"SDK B \u00e9"};
      fs::create_directory(firstSdk); fs::create_directory(secondSdk);
      write(firstSdk / "common.h", "same-header-bytes"); write(secondSdk / "common.h", "same-header-bytes");
      write(secondSdk / "newly visible.h", "different-namespace");
      Junction alias{root.path / "selected SDK", firstSdk};
      const auto before = d::windows_input_facts(alias.handle->value);
      require(before && before->tag == IO_REPARSE_TAG_MOUNT_POINT && !before->reparseLookupIdentity.empty(),
          "junction lookup payload is absent from the actual Windows observation");
      FILE_BASIC_INFO times{};
      require(GetFileInformationByHandleEx(alias.handle->value, FileBasicInfo, &times, static_cast<DWORD>(sizeof(times))),
          "cannot capture junction timestamps");
      InputFingerprintSession beforeInputs;
      bool sawJunction = false, sawRoot = false; unsigned visits = 0; std::string issue;
      require(nd::observe_native_path_bindings(alias.path / "common.h", [&](const auto &entry, bool follow) {
          require(entry.is_absolute(), "native path traversal observed an ambient drive-relative prefix");
          if (entry == alias.path && !follow) sawJunction = true;
          if (entry == alias.path.root_path() && !follow) sawRoot = true;
          return beforeInputs.file_observation_identity(entry, follow).has_value();
        }, [&] { return ++visits < 4096; }, issue) && sawJunction && sawRoot,
          "native path traversal missed a junction or its logical drive root");
      nd::CompilerProbeInputs observed;
      require(observed.capture_dependencies({alias.path / "common.h"}, {alias.path}, root.path, beforeInputs),
          "cannot capture actual compiler lookup inputs through a junction");
      alias.target(secondSdk);
      times.FileAttributes = 0; // Retain attributes while restoring recorded times.
      require(SetFileInformationByHandle(alias.handle->value, FileBasicInfo, &times, static_cast<DWORD>(sizeof(times))),
          "cannot restore owned junction timestamps after retargeting");
      const auto after = d::windows_input_facts(alias.handle->value);
      require(after && after->fileId == before->fileId && after->volume == before->volume && after->modified == before->modified &&
          after->reparseLookupIdentity != before->reparseLookupIdentity, "junction retargeting lost its physical identity or reused an old lookup payload");
      auto identicalMetadata = *before; identicalMetadata.reparseLookupIdentity = after->reparseLookupIdentity;
      require(d::windows_input_facts_identity(identicalMetadata) != d::windows_input_facts_identity(*before),
          "equal metadata suppressed different literal junction targets");
      InputFingerprintSession afterInputs;
      require(!observed.matches(afterInputs) && afterInputs.sha256_file_identity(alias.path / "common.h") == sha256_hex("same-header-bytes"),
          "retargeted SDK namespace reused old observations merely because existing header bytes were unchanged");
      alias.target(firstSdk);
      const auto restored = d::windows_input_facts(alias.handle->value);
      require(restored && restored->reparseLookupIdentity == before->reparseLookupIdentity,
          "junction lookup content failed to recover after A-to-B-to-A retargeting");
    }
    std::cout << checks << " Windows handle/input identity checks passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
